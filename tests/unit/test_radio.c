/****************************************************************************
 * pnut-os/tests/unit/test_radio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Radio (RFC 0034) against a fake LoRa radio and a fake Service states,
 * with Settings in the same loop: the owner's choice of who has the radio,
 * one caller at a time, no send before a region or on a busy channel, the
 * packets heard as a stream (a slow reader losing the oldest), every send
 * checked against EU868, airplane mode, and the antenna setting.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>
#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/settings.pnut.h"

#include "packetradio.h"
#include "settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RADIO_SERVICE    "radio"
#define RADIO_STATES     "test-states"
#define FAKE_QUEUE       16

/* The program the owner chose, and another with the permission too */

#define MESH             "org.example.mesh"
#define OTHER            "org.example.other"
#define DIAGNOSTICS      "ui"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct rad_s;
typedef CODE bool (*rad_step_t)(FAR struct rad_s *t);

struct rad_s
{
  FAR struct pnut_loop_s *loop;
  rad_step_t steps;
  int last;
  struct settings_s settings;
  struct radio_s radio;
  struct radio_part_s part;
  struct pnut_module_s module;
  struct pnut_module_s states_module;
  struct pnut_services_server_s states;
  struct pnut_radio_client_s client;
  struct pnut_radio_client_s other;
  struct pnut_settings_client_s set;
  struct pnut_radio_info_reader_s reader;
  FAR struct pnut_publisher_s *airplane;
  char dir[64];
  char sdir[80];
  bool no_settings;               /* Settings does not run */
  int step;
  int ticks;
  bool waiting;
  int status;                     /* The last answer's */
  uint32_t code;
  uint32_t wait_s;
  uint32_t air_us;
  pnut_radio_info_t state;        /* The topic's last */

  /* Who calls, as the fake Service states tells it; by default the
   * program chosen, with the permission
   */

  FAR const char *who;
  bool shell;
  bool permitted;
  int who_status;
  int asked;

  /* The caller's stream */

  uint16_t stream;
  bool streaming;
  int ended;                      /* Its end's status, -1 while open */
  uint8_t got[32];                /* Each packet's first byte */
  int ngot;

  /* A send answered while the test goes on */

  bool bg_waiting;
  int bg_status;
  uint32_t bg_code;

  /* The fake radio.  open, setup and send run on the worker: they count
   * what goes wrong in bad rather than assert there.
   */

  int pipe[2];
  volatile int bad;
  volatile bool open_fails;
  volatile bool block_open;       /* An open waits for gate */
  volatile bool in_open;
  volatile uint32_t setup_fails_hz;
  volatile int clear;             /* What the channel's check answers */
  volatile int looks;
  volatile bool block_clear;      /* A check waits for gate */
  volatile bool in_clear;
  volatile bool block;            /* A send waits for gate */
  volatile bool in_send;
  sem_t gate;
  bool opened;
  int opens;
  int setups;
  struct radio_lora_s lora;       /* Its last setup's */
  uint8_t listen;
  uint32_t listen_us;
  uint32_t sleep_us;
  uint8_t queue[FAKE_QUEUE];
  int qhead;
  int qcount;
  pthread_mutex_t lock;
  int sends;
  uint8_t sent[RADIO_PAYLOAD];
  size_t sent_len;
  volatile int antennas;
  volatile bool block_antenna;    /* A switch of the line waits for gate */
  volatile bool in_antenna;
  volatile bool internal;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint64_t g_now = 1000 * 60000;  /* Minute 1000 */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t fake_now(void)
{
  return g_now;
}

/* The fake radio: packets heard are bytes queued, the pipe readable while
 * any waits
 */

static int fake_open(FAR void *arg, FAR const char *path)
{
  FAR struct rad_s *t = arg;

  if (strcmp(path, "/dev/fake_lora") != 0 || t->opened)
    {
      t->bad++;
    }

  if (t->open_fails)
    {
      return -EIO;
    }

  if (t->block_open)
    {
      t->in_open = true;
      while (sem_wait(&t->gate) < 0);
      t->in_open = false;
    }

  t->opened = true;
  t->opens++;
  return t->pipe[0];
}

static void fake_close(FAR void *arg)
{
  FAR struct rad_s *t = arg;
  char c;

  if (!t->opened)
    {
      t->bad++;
    }

  t->opened = false;
  t->qcount = 0;
  while (read(t->pipe[0], &c, 1) == 1);
}

static int fake_setup(FAR void *arg, FAR const struct radio_lora_s *lora,
                      uint8_t listen, uint32_t listen_us, uint32_t sleep_us)
{
  FAR struct rad_s *t = arg;

  if (!t->opened)
    {
      t->bad++;
    }

  t->setups++;
  if (lora->freq_hz == t->setup_fails_hz)
    {
      return -EINVAL;
    }

  t->lora      = *lora;
  t->listen    = listen;
  t->listen_us = listen_us;
  t->sleep_us  = sleep_us;
  return OK;
}

static int fake_receive(FAR void *arg, FAR struct radio_heard_s *heard)
{
  FAR struct rad_s *t = arg;
  char c;

  if (t->qcount == 0)
    {
      return 0;
    }

  assert_int_equal(read(t->pipe[0], &c, 1), 1);
  memset(heard, 0, sizeof(*heard));
  heard->len      = 3;
  heard->data[0]  = t->queue[t->qhead];
  heard->data[1]  = 0xaa;
  heard->data[2]  = 0xbb;
  heard->rssi_dbm = -90;
  heard->snr_cdb  = 725;
  t->qhead = (t->qhead + 1) % FAKE_QUEUE;
  t->qcount--;
  return 1;
}

static int fake_clear(FAR void *arg)
{
  FAR struct rad_s *t = arg;

  if (!t->opened)
    {
      t->bad++;
    }

  t->looks++;
  if (t->block_clear)
    {
      t->in_clear = true;
      while (sem_wait(&t->gate) < 0);
      t->in_clear = false;
    }

  return t->clear;
}

/* A packet goes on the air only once the channel was found clear, or by a
 * driver that cannot tell
 */

static int fake_send(FAR void *arg, FAR const uint8_t *data, size_t len)
{
  FAR struct rad_s *t = arg;

  if (t->looks == 0 || (t->clear != 1 && t->clear != -ENOSYS))
    {
      t->bad++;
    }

  if (t->block)
    {
      t->in_send = true;
      while (sem_wait(&t->gate) < 0);
      t->in_send = false;
    }

  pthread_mutex_lock(&t->lock);
  memcpy(t->sent, data, len);
  t->sent_len = len;
  t->sends++;
  pthread_mutex_unlock(&t->lock);
  return OK;
}

static int fake_antenna(FAR void *arg, FAR const char *line, bool internal)
{
  FAR struct rad_s *t = arg;

  if (strcmp(line, "/dev/fake_ant") != 0)
    {
      t->bad++;
    }

  if (t->block_antenna)
    {
      t->in_antenna = true;
      while (sem_wait(&t->gate) < 0);
      t->in_antenna = false;
    }

  t->internal = internal;
  t->antennas++;
  return OK;
}

static const struct radio_dev_ops_s g_fake =
{
  fake_open,
  fake_close,
  fake_setup,
  fake_receive,
  fake_clear,
  fake_send,
  fake_antenna
};

/* A packet heard by the fake, its first byte n */

static void fake_hear(FAR struct rad_s *t, uint8_t n)
{
  assert_true(t->qcount < FAKE_QUEUE);
  t->queue[(t->qhead + t->qcount) % FAKE_QUEUE] = n;
  t->qcount++;
  assert_int_equal(write(t->pipe[1], "x", 1), 1);
}

/* The fake Service states: Who alone, asked of the caller's own task for
 * the LoRa radio's permission
 */

static void fake_who(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_who_request_t *in,
                     FAR void *arg)
{
  FAR struct rad_s *t = arg;
  pnut_services_who_reply_t out;

  assert_int_equal(in->pid, getpid());
  assert_string_equal(in->permission, "radio.lora");
  t->asked++;
  if (t->who_status != PNUT_STATUS_OK)
    {
      pnut_services_fail(server, req, t->who_status, 0, "cannot tell");
      return;
    }

  memset(&out, 0, sizeof(out));
  strlcpy(out.name, t->shell ? "" : t->who, sizeof(out.name));
  out.shell     = t->shell;
  out.permitted = t->permitted || t->shell;
  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_states =
{
  .who = fake_who
};

/* Who calls from now on */

static void rad_as(FAR struct rad_s *t, FAR const char *who)
{
  t->shell = who == NULL;
  t->who   = who;
}

/* Calls to Radio */

static void rad_lora(FAR pnut_radio_lora_t *lora, uint32_t hz,
                     uint32_t bw, uint32_t sf, int32_t dbm)
{
  memset(lora, 0, sizeof(*lora));
  lora->frequency_hz     = hz;
  lora->bandwidth_hz     = bw;
  lora->spreading_factor = sf;
  lora->coding_rate      = 5;
  lora->sync_word        = 0x12;
  lora->preamble         = 16;
  lora->power_dbm        = dbm;
  lora->crc              = true;
}

static void rad_opened(FAR struct pnut_radio_client_s *client, int status,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  t->status  = status;
  t->code    = err != NULL ? err->code : 0;
  t->wait_s  = err != NULL ? err->wait_s : 0;
  t->waiting = false;
  if (status != PNUT_STATUS_OK && client == &t->client)
    {
      t->streaming = false;
    }
}

static void rad_item(FAR struct pnut_radio_client_s *client, int status,
                     FAR const pnut_radio_packet_t *item, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  if (item == NULL)
    {
      t->ended     = status;
      t->streaming = false;
      return;
    }

  assert_int_equal(item->data.size, 3);
  assert_int_equal(item->data.bytes[1], 0xaa);
  assert_int_equal(item->rssi_dbm, -90);
  assert_int_equal(item->snr_cdb, 725);
  assert_int_equal(item->ended_ms, g_now);
  assert_true(t->ngot < (int)sizeof(t->got));
  t->got[t->ngot++] = item->data.bytes[0];
}

static void rad_open_listen(FAR struct rad_s *t,
                            FAR struct pnut_radio_client_s *client,
                            FAR const pnut_radio_lora_t *lora,
                            uint16_t credit, pnut_radio_listen_t listen,
                            uint32_t listen_us, uint32_t sleep_us)
{
  pnut_radio_open_request_t req;
  uint16_t stream;

  memset(&req, 0, sizeof(req));
  strlcpy(req.radio, "lora", sizeof(req.radio));
  req.has_lora  = true;
  req.lora      = *lora;
  req.listen    = listen;
  req.listen_us = listen_us;
  req.sleep_us  = sleep_us;
  t->waiting    = true;
  assert_int_equal(pnut_radio_open(client, &req, credit, 0, rad_opened,
                                   rad_item, t, &stream), 0);
  if (client == &t->client)
    {
      t->stream    = stream;
      t->streaming = true;
      t->ended     = -1;
    }
}

static void rad_open(FAR struct rad_s *t,
                     FAR struct pnut_radio_client_s *client,
                     FAR const pnut_radio_lora_t *lora, uint16_t credit)
{
  rad_open_listen(t, client, lora, credit,
                  PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS, 0, 0);
}

static void rad_sent(FAR struct pnut_radio_client_s *client, int status,
                     FAR const pnut_radio_send_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  t->status  = status;
  t->code    = err != NULL ? err->code : 0;
  t->wait_s  = err != NULL ? err->wait_s : 0;
  t->air_us  = out != NULL ? out->air_us : 0;
  t->waiting = false;
}

static void rad_send_spare(FAR struct rad_s *t,
                           FAR struct pnut_radio_client_s *client,
                           size_t len, bool spare)
{
  pnut_radio_send_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.radio, "lora", sizeof(req.radio));
  memset(req.data.bytes, 0x5a, len);
  req.data.size = len;
  req.spare     = spare;
  t->waiting    = true;
  assert_int_equal(pnut_radio_send(client, &req, 0, rad_sent, t), 0);
}

static void rad_send(FAR struct rad_s *t,
                     FAR struct pnut_radio_client_s *client, size_t len)
{
  rad_send_spare(t, client, len, false);
}

/* A send answered later, the test going on meanwhile */

static void rad_sent_bg(FAR struct pnut_radio_client_s *client, int status,
                        FAR const pnut_radio_send_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  t->bg_status  = status;
  t->bg_code    = err != NULL ? err->code : 0;
  t->bg_waiting = false;
}

static void rad_send_bg(FAR struct rad_s *t,
                        FAR struct pnut_radio_client_s *client, size_t len)
{
  pnut_radio_send_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.radio, "lora", sizeof(req.radio));
  memset(req.data.bytes, 0x3c, len);
  req.data.size = len;
  t->bg_waiting = true;
  assert_int_equal(pnut_radio_send(client, &req, 30000, rad_sent_bg, t),
                   0);
}

static void rad_configured(FAR struct pnut_radio_client_s *client,
                           int status, FAR const pnut_radio_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  t->status  = status;
  t->code    = err != NULL ? err->code : 0;
  t->waiting = false;
}

static void rad_configure_listen(FAR struct rad_s *t,
                                 FAR struct pnut_radio_client_s *client,
                                 FAR const pnut_radio_lora_t *lora,
                                 pnut_radio_listen_t listen,
                                 uint32_t listen_us, uint32_t sleep_us)
{
  pnut_radio_configure_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.radio, "lora", sizeof(req.radio));
  req.has_lora  = true;
  req.lora      = *lora;
  req.listen    = listen;
  req.listen_us = listen_us;
  req.sleep_us  = sleep_us;
  t->waiting    = true;
  assert_int_equal(pnut_radio_configure(client, &req, 0, rad_configured,
                                        t), 0);
}

static void rad_configure(FAR struct rad_s *t,
                          FAR struct pnut_radio_client_s *client,
                          FAR const pnut_radio_lora_t *lora)
{
  rad_configure_listen(t, client, lora,
                       PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS, 0, 0);
}

static void rad_set_done(FAR struct pnut_settings_client_s *client,
                         int status, FAR const pnut_settings_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  t->waiting = false;
}

static void rad_set(FAR struct rad_s *t, FAR const char *key,
                    FAR const char *text)
{
  pnut_settings_set_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.owner, PNUT_RADIO_SETTINGS_OWNER, sizeof(req.owner));
  strlcpy(req.key, key, sizeof(req.key));
  req.has_value              = true;
  req.value.which_value      = PNUT_SETTING_VALUE_TEXT_TAG;
  strlcpy(req.value.value.text, text, sizeof(req.value.value.text));
  t->waiting = true;
  assert_int_equal(pnut_settings_set(&t->set, &req, 0, rad_set_done, t),
                   0);
}

static void rad_airplane(FAR struct rad_s *t, bool on)
{
  pnut_airplane_mode_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.on = on;
  assert_int_equal(pnut_airplane_mode_publish(t->airplane, &msg), 0);
}

/****************************************************************************
 * Name: rad_listen
 *
 * Description:
 *   Opened, the radio is set up as asked and listens; the packets heard
 *   come in order; the topic says who has it; the stream ended, the radio
 *   is closed and free.
 *
 ****************************************************************************/

static bool rad_listen(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (t->state.region[0] == '\0')
          {
            return false;         /* Read by Radio, not told yet */
          }

        assert_int_equal(t->state.radios_count, 1);
        assert_false(t->state.radios[0].open);
        assert_string_equal(t->state.region, "EU868");
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 8);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!t->state.radios[0].open)
          {
            return false;
          }

        assert_int_equal(t->state.radios[0].pid, getpid());
        assert_string_equal(t->state.radios[0].program, MESH);
        assert_false(t->state.radios[0].shell);
        assert_true(t->opened);
        assert_int_equal(t->lora.freq_hz, 869525000);
        assert_int_equal(t->lora.bw_hz, 250000);
        assert_int_equal(t->lora.bw_code, 0x05);
        assert_int_equal(t->lora.sf, 11);
        assert_false(t->lora.ldro);
        assert_int_equal(t->listen, PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS);
        fake_hear(t, 1);
        fake_hear(t, 2);
        break;

      case 2:
        if (t->ngot < 2)
          {
            return false;
          }

        assert_int_equal(t->got[0], 1);
        assert_int_equal(t->got[1], 2);
        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        break;

      case 3:                     /* Given back */
        if (t->opened || t->state.radios[0].open)
          {
            return false;
          }

        assert_int_equal(t->opens, 1);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_one_caller
 *
 * Description:
 *   While one caller has the radio, another is told it is busy, and may
 *   neither send nor configure; a radio of another name does not exist.
 *   The first gone, the other may open it.
 *
 ****************************************************************************/

static bool rad_one_caller(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;
  pnut_radio_open_request_t req;
  uint16_t stream;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_open(t, &t->other, &lora, 4);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BUSY);
        rad_send(t, &t->other, 10);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_OPEN);
        rad_configure(t, &t->other, &lora);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_OPEN);
        assert_int_equal(t->sends, 0);

        memset(&req, 0, sizeof(req));
        strlcpy(req.radio, "uwb", sizeof(req.radio));
        req.has_lora = true;
        req.lora     = lora;
        t->waiting   = true;
        assert_int_equal(pnut_radio_open(&t->other, &req, 1, 0, rad_opened,
                                         rad_item, t, &stream), 0);
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NO_RADIO);
        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        break;

      case 6:
        if (t->state.radios[0].open)
          {
            return false;
          }

        rad_open(t, &t->other, &lora, 4);
        break;

      case 7:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        assert_int_equal(t->opens, 2);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_cancel_early
 *
 * Description:
 *   A caller that opens the radio and changes its mind at once, before the
 *   answer: the radio opens all the same, and is given back with no packet
 *   heard, free for another.
 *
 ****************************************************************************/

static bool rad_cancel_early(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        rad_open(t, &t->client, &lora, 4);
        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        t->waiting = false;
        break;

      case 1:
        if (t->opens == 0 || t->opened || t->state.radios[0].open)
          {
            assert_true(t->ticks < 100);
            return false;
          }

        rad_open(t, &t->other, &lora, 4);
        break;

      case 2:
        if (t->waiting)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        assert_int_equal(t->opens, 2);
        assert_int_equal(t->ngot, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_cancel_again
 *
 * Description:
 *   A caller that opens the radio, cancels at once, and opens it again
 *   while Radio still sets it up: told to ask again in a second, not that
 *   another program has it.  Another caller is told that.  Asked again
 *   once the first is given back, it opens.
 *
 ****************************************************************************/

static bool rad_cancel_again(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting && t->step != 1)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        rad_as(t, DIAGNOSTICS);
        t->block_open = true;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        if (!t->in_open)
          {
            return false;
          }

        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        t->status = -1;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_YET);
        assert_int_equal(t->wait_s, 1);
        rad_as(t, NULL);
        rad_open(t, &t->other, &lora, 4);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BUSY);
        assert_int_equal(t->wait_s, 0);
        rad_as(t, DIAGNOSTICS);
        t->block_open = false;
        sem_post(&t->gate);
        break;

      case 4:
        if (t->opens == 0 || t->opened || t->state.radios[0].open)
          {
            assert_true(t->ticks < 100);
            return false;
          }

        rad_open(t, &t->client, &lora, 4);
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        assert_int_equal(t->opens, 2);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_rules
 *
 * Description:
 *   At 869.525 MHz the chip's 22 dBm goes out, with its air time counted.
 *   At 868.1 MHz (25 mW) 22 dBm is refused, 14 dBm goes; 255 bytes at
 *   SF12 take 9.28 s, so the sub-band's 36 s an hour take three, not a
 *   fourth (16 symbols of preamble).  A channel across two sub-bands is
 *   refused; one outside the radio's band is not taken.  A duty cycle
 *   takes up to 262 s a turn.  The longest preamble at SF12 and 7.8 kHz
 *   is too long to count: refused, not counted as nothing.
 *
 ****************************************************************************/

static bool rad_rules(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 50);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 1);
        assert_int_equal(t->sent_len, 50);
        assert_int_equal(t->air_us, 641024);
        rad_lora(&lora, 868100000, 125000, 12, 22);
        rad_configure(t, &t->client, &lora);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->lora.ldro);
        rad_send(t, &t->client, 255);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_POWER);
        rad_lora(&lora, 868100000, 125000, 12, 14);
        rad_configure(t, &t->client, &lora);
        break;

      case 5:
      case 6:
      case 7:
        if (t->step > 5)
          {
            assert_int_equal(t->status, PNUT_STATUS_OK);
            assert_int_equal(t->air_us, 9281536);
          }

        rad_send(t, &t->client, 255);
        break;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 255);
        break;

      case 9:                     /* The fourth: over the hour's 36 s */
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->sends, 4);
        if (t->state.radios[0].air_ms < 3 * 9282)
          {
            return false;
          }

        rad_lora(&lora, 865000000, 250000, 9, 14);
        rad_configure(t, &t->client, &lora);
        break;

      case 10:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 10);
        break;

      case 11:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BAND);
        rad_lora(&lora, 862990000, 125000, 9, 14);
        rad_configure(t, &t->client, &lora);
        break;

      case 12:                    /* A duty cycle: a sleep too long */
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BAND);
        rad_lora(&lora, 868100000, 125000, 9, 14);
        rad_configure_listen(t, &t->client, &lora,
                             PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE,
                             10000, RADIO_DUTY_MAX + 1);
        break;

      case 13:                    /* The longest listen */
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_CONFIG);
        rad_lora(&lora, 868100000, 125000, 9, 14);
        rad_configure_listen(t, &t->client, &lora,
                             PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE,
                             RADIO_DUTY_MAX, 100000);
        break;

      case 14:                    /* Air time too long to count */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->listen,
                         PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE);
        assert_int_equal(t->listen_us, RADIO_DUTY_MAX);
        assert_int_equal(t->sleep_us, 100000);
        rad_lora(&lora, 868100000, 7812, 12, 14);
        lora.preamble = 65535;
        rad_configure(t, &t->client, &lora);
        break;

      case 15:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->lora.preamble, 65535);
        rad_send(t, &t->client, 10);
        break;

      case 16:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->sends, 4);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_slow_reader
 *
 * Description:
 *   A caller with no credit: of 12 packets heard at once, Radio keeps the
 *   8 newest, gives the first of them for the one credit it had, and the
 *   rest once credit comes.
 *
 ****************************************************************************/

static bool rad_slow_reader(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;
  int i;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 1);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        for (i = 1; i <= 12; i++)
          {
            fake_hear(t, i);
          }

        break;

      case 2:
        if (t->qcount > 0 || t->ticks < 3)
          {
            return false;
          }

        assert_int_equal(t->ngot, 1);
        assert_int_equal(t->got[0], 5);
        assert_int_equal(pnut_radio_open_credit(&t->client, t->stream, 20),
                         0);
        break;

      case 3:
        if (t->ngot < 8 || t->ticks < 3)
          {
            return false;
          }

        assert_int_equal(t->ngot, 8);
        for (i = 0; i < 8; i++)
          {
            assert_int_equal(t->got[i], 5 + i);
          }

        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_airplane_mode
 *
 * Description:
 *   Airplane mode closes the radio, its caller keeping it; a send is
 *   refused; off again, the radio opens as it was set up.
 *
 ****************************************************************************/

static bool rad_airplane_mode(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        rad_airplane(t, true);
        break;

      case 2:
        if (t->opened || !t->state.airplane)
          {
            return false;
          }

        assert_true(t->state.radios[0].open);
        rad_send(t, &t->client, 10);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIRPLANE);
        rad_airplane(t, false);
        break;

      case 4:
        if (!t->opened)
          {
            return false;
          }

        assert_int_equal(t->opens, 2);
        assert_int_equal(t->lora.freq_hz, 869525000);
        assert_true(t->streaming);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_antenna
 *
 * Description:
 *   The internal antenna at start; the external chosen, its line switched
 *   and its 3 dBi counted: 14 dBm at 868.1 MHz is then over 25 mW, 13 dBm
 *   is not.
 *
 ****************************************************************************/

static bool rad_antenna(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        assert_true(t->antennas >= 1);
        assert_true(t->internal);
        rad_set(t, "lora.antenna", "external");
        break;

      case 1:
        if (t->internal)
          {
            return false;
          }

        rad_lora(&lora, 868100000, 125000, 7, 14);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 10);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_POWER);
        rad_lora(&lora, 868100000, 125000, 7, 13);
        rad_configure(t, &t->client, &lora);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 10);
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->air_us, 49408);
        break;
    }

  return true;
}

/* The external antenna chosen before the phone started: its line is
 * switched once Settings is read
 */

static bool rad_antenna_kept(FAR struct rad_s *t)
{
  return !t->internal && t->antennas > 0;
}

/****************************************************************************
 * Name: rad_mid_send
 *
 * Description:
 *   While a send is on the air nothing else reaches the radio: a Configure
 *   and another caller's Open are told it is busy.  Its caller gone, the
 *   radio stays open until the send ends, and the next caller is told to
 *   ask again; then it closes, and that caller's Open sets the radio up
 *   with its own configuration.  Airplane mode during a send closes the
 *   radio once it ends, and its end opens it again.
 *
 ****************************************************************************/

static bool rad_mid_send(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 868100000, 125000, 7, 14);
  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->block = true;
        rad_send_bg(t, &t->client, 50);
        break;

      case 2:                     /* On the air */
        if (!t->in_send)
          {
            return false;
          }

        rad_configure(t, &t->client, &lora);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_SENDING);
        rad_open(t, &t->other, &lora, 4);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BUSY);
        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        break;

      case 5:                     /* Given back, still sending */
        if (t->state.radios[0].open)
          {
            return false;
          }

        assert_true(t->opened);
        rad_open(t, &t->other, &lora, 4);
        break;

      case 6:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_YET);
        assert_int_equal(t->wait_s, 1);
        t->block = false;
        sem_post(&t->gate);
        break;

      case 7:                     /* Sent, then closed */
        if (t->opened || t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->bg_status, PNUT_STATUS_OK);
        assert_int_equal(t->opens, 1);
        rad_open(t, &t->other, &lora, 4);
        break;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        assert_int_equal(t->opens, 2);
        assert_int_equal(t->lora.freq_hz, 868100000);
        assert_int_equal(t->lora.power_dbm, 14);
        t->block = true;
        rad_send_bg(t, &t->other, 10);
        break;

      case 9:
        if (!t->in_send)
          {
            return false;
          }

        rad_airplane(t, true);
        break;

      case 10:                    /* Open until the send ends */
        if (!t->state.airplane || t->ticks < 2)
          {
            return false;
          }

        assert_true(t->opened);
        t->block = false;
        sem_post(&t->gate);
        break;

      case 11:
        if (t->opened || t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->bg_status, PNUT_STATUS_OK);
        rad_airplane(t, false);
        break;

      case 12:
        if (!t->opened)
          {
            return false;
          }

        assert_int_equal(t->opens, 3);
        assert_int_equal(t->lora.freq_hz, 868100000);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_failures
 *
 * Description:
 *   A radio that does not open fails the Open, and nobody holds it.  A
 *   configuration the radio does not take fails the Configure with the
 *   one before set up again, and the radio still sends.
 *
 ****************************************************************************/

static bool rad_failures(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        t->open_fails = true;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_INTERNAL);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_FAILED);
        assert_false(t->state.radios[0].open);
        assert_false(t->opened);
        t->open_fails = false;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->setups, 1);
        t->setup_fails_hz = 868300000;
        rad_lora(&lora, 868300000, 125000, 7, 14);
        rad_configure(t, &t->client, &lora);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_CONFIG);
        assert_int_equal(t->setups, 3);
        assert_int_equal(t->lora.freq_hz, 869525000);
        assert_true(t->state.radios[0].open);
        rad_send(t, &t->client, 50);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->air_us, 641024);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_choice
 *
 * Description:
 *   A phone as it starts: LoRa off, no region.  Nobody opens the radio but
 *   Diagnostics and the shell, and those only listen: a send is refused.
 *   A program without the permission is told so.  The owner chooses MESH:
 *   the shell's stream ends and the radio sleeps; MESH opens it, the shell
 *   and OTHER may not.  Its sends are refused too, until the owner
 *   confirms the region.  OTHER chosen, then off: the same, each time.
 *
 ****************************************************************************/

static bool rad_choice(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        if (t->state.suggested[0] == '\0')
          {
            return false;
          }

        assert_int_equal(t->state.radios_count, 1);
        assert_string_equal(t->state.region, "");
        assert_string_equal(t->state.suggested, "EU868");
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_OFF);
        assert_int_equal(t->opens, 0);
        t->permitted = false;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 2:                     /* No permission, off or not */
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_PERMISSION);
        t->permitted = true;
        rad_as(t, "ui");
        rad_open(t, &t->client, &lora, 4);
        break;

      case 3:                     /* Diagnostics */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        rad_send(t, &t->client, 10);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NO_PLAN);
        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        break;

      case 5:
        if (t->opened)
          {
            return false;
          }

        rad_as(t, NULL);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 6:                     /* The shell */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!t->state.radios[0].open)
          {
            return false;
          }

        assert_true(t->state.radios[0].shell);
        assert_string_equal(t->state.radios[0].program, "");
        rad_send(t, &t->client, 10);
        break;

      case 7:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NO_PLAN);
        rad_set(t, "lora.app", MESH);
        break;

      case 8:                     /* The shell left out */
        if (t->streaming || t->opened || t->state.radios[0].open)
          {
            return false;
          }

        assert_int_equal(t->ended, PNUT_STATUS_DENIED);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BUSY);
        rad_as(t, OTHER);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 10:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BUSY);
        rad_as(t, MESH);
        t->permitted = false;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 11:                    /* The one chosen, no permission */
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_PERMISSION);
        t->permitted = true;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 12:                    /* It listens; a send needs a region */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->opened);
        if (!t->state.radios[0].open)
          {
            return false;
          }

        assert_string_equal(t->state.radios[0].program, MESH);
        rad_send(t, &t->client, 10);
        break;

      case 13:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NO_PLAN);
        assert_int_equal(t->sends, 0);
        rad_set(t, "region", "EU868");
        break;

      case 14:
        if (strcmp(t->state.region, "EU868") != 0)
          {
            return false;
          }

        rad_send(t, &t->client, 10);
        break;

      case 15:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 1);
        assert_true(t->streaming);
        rad_set(t, "lora.app", OTHER);
        break;

      case 16:
        if (t->streaming || t->opened || t->state.radios[0].open)
          {
            return false;
          }

        assert_int_equal(t->ended, PNUT_STATUS_DENIED);
        rad_as(t, OTHER);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 17:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_set(t, "lora.app", "off");
        break;

      case 18:
        if (t->streaming || t->opened || t->state.radios[0].open)
          {
            return false;
          }

        assert_int_equal(t->ended, PNUT_STATUS_DENIED);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 19:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_OFF);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_choice_opening
 *
 * Description:
 *   The owner chooses another program while the radio is being set up for
 *   the one before: that one never gets it, and the radio sleeps again.
 *   Chosen while a packet is on the air, the stream ends at once, the
 *   packet goes out and is answered, then the radio sleeps.
 *
 ****************************************************************************/

static bool rad_choice_opening(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting && t->step != 1 && t->step != 2)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        t->block_open = true;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        if (!t->in_open)
          {
            return false;
          }

        rad_set(t, "lora.app", OTHER);
        break;

      case 2:
        if (strcmp(t->radio.settings.values.lora_app, OTHER) != 0)
          {
            return false;
          }

        t->status     = -1;
        t->block_open = false;
        t->waiting    = true;     /* The Open, once let through */
        sem_post(&t->gate);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_BUSY);
        if (t->opened)
          {
            return false;
          }

        assert_int_equal(t->opens, 1);
        assert_false(t->state.radios[0].open);
        rad_as(t, OTHER);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->block = true;
        rad_send_bg(t, &t->client, 50);
        break;

      case 5:
        if (!t->in_send)
          {
            return false;
          }

        rad_set(t, "lora.app", "off");
        break;

      case 6:
        if (t->streaming)
          {
            return false;
          }

        assert_int_equal(t->ended, PNUT_STATUS_DENIED);
        assert_true(t->bg_waiting);
        assert_true(t->opened);
        t->block = false;
        sem_post(&t->gate);
        break;

      case 7:
        if (t->bg_waiting || t->opened)
          {
            return false;
          }

        assert_int_equal(t->bg_status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 1);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_choice_ready
 *
 * Description:
 *   The owner's choice leaves the antenna line alone, so that the program
 *   chosen, which opens the radio as soon as it hears of it, gets it.
 *   While the line is switched, for its own setting, an Open is told to
 *   ask again.
 *
 ****************************************************************************/

static bool rad_choice_ready(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        if (t->antennas == 0 || t->radio.job != 0)
          {
            return false;         /* The line set at the start */
          }

        t->block_antenna = true;
        rad_set(t, "lora.app", OTHER);
        break;

      case 1:
        if (strcmp(t->radio.settings.values.lora_app, OTHER) != 0)
          {
            return false;
          }

        rad_as(t, OTHER);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        break;

      case 3:
        if (t->opened)
          {
            return false;
          }

        rad_set(t, "lora.antenna", "external");
        break;

      case 4:
        if (!t->in_antenna)
          {
            return false;
          }

        rad_open(t, &t->client, &lora, 4);
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_YET);
        assert_int_equal(t->wait_s, 1);
        t->block_antenna = false;
        sem_post(&t->gate);
        break;

      case 6:
        if (t->radio.job != 0)
          {
            return false;
          }

        assert_false(t->internal);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 7:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->opens, 2);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_not_yet
 *
 * Description:
 *   A caller Service states cannot tell now asks again, and is not told
 *   that it may not; one that is no program's has no permission.
 *
 ****************************************************************************/

static bool rad_not_yet(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        t->who_status = PNUT_STATUS_UNAVAILABLE;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_YET);
        assert_int_equal(t->wait_s, 1);
        t->who_status = PNUT_STATUS_NOTFOUND;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_PERMISSION);
        t->who_status = PNUT_STATUS_OK;
        rad_open(t, &t->client, &lora, 4);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->asked, 3);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_no_settings
 *
 * Description:
 *   Before Radio has read the owner's choice, a program is told to ask
 *   again, not that LoRa is off.
 *
 ****************************************************************************/

static bool rad_no_settings(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NOT_YET);
        assert_int_equal(t->wait_s, 1);
        assert_int_equal(t->opens, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_region_kept, rad_region_auto
 *
 * Description:
 *   A phone whose owner had set EU868 keeps it, and sends.  One that had
 *   "auto", the region assumed from the radio's band, has none now.
 *
 ****************************************************************************/

static bool rad_region_kept(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (t->state.region[0] == '\0')
          {
            return false;         /* Read by Radio, not told yet */
          }

        assert_string_equal(t->state.region, "EU868");
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 10);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        break;
    }

  return true;
}

static bool rad_region_auto(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        assert_string_equal(t->state.region, "");
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 10);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_NO_PLAN);
        assert_int_equal(t->sends, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_air_again
 *
 * Description:
 *   The hour's share of a sub-band used up, 15 s into a minute: the
 *   refusal says when the packet fits, 61 minutes from that minute's
 *   start.  A second before that it is refused still, then it goes.  The
 *   region unset and set again meanwhile does not give the share back.
 *
 ****************************************************************************/

static bool rad_air_again(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        g_now = 2000 * 60000 + 15000;
        rad_lora(&lora, 868100000, 125000, 12, 14);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
      case 2:
      case 3:
      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send(t, &t->client, 255);
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->wait_s, 61 * 60 - 15);
        rad_set(t, "region", "unset");
        break;

      case 6:
        if (t->state.region[0] != '\0')
          {
            return false;
          }

        assert_int_equal(t->state.radios[0].air_ms, 3 * 9282);
        rad_set(t, "region", "EU868");
        break;

      case 7:
        if (t->state.region[0] == '\0')
          {
            return false;
          }

        g_now += (61 * 60 - 15 - 1) * 1000;
        rad_send(t, &t->client, 255);
        break;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->wait_s, 1);
        assert_int_equal(t->sends, 3);
        g_now += 1000;
        rad_send(t, &t->client, 255);
        break;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 4);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_half
 *
 * Description:
 *   Packets nobody waits for have half of the hour's share.  At 868.1 MHz
 *   that is 18 s, and 255 bytes at SF12 take 9.28 s, 10 bytes 1.25 s: one
 *   long one goes, not a second.  Another packet goes, past the half; then
 *   not even a short spare one, until the first leaves the count, and a
 *   long one only once both have.  At 868.9 MHz (0.1 %, 3.6 s an hour) a
 *   spare packet of 2.24 s never fits in the half; another goes.
 *
 ****************************************************************************/

static bool rad_half(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:                     /* 15 s into minute 3000 */
        g_now = 3000 * 60000 + 15000;
        rad_lora(&lora, 868100000, 125000, 12, 14);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send_spare(t, &t->client, 255, true);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->air_us, 9281536);
        g_now += 10 * 60000;
        rad_send_spare(t, &t->client, 255, true);
        break;

      case 3:                     /* The same packet, not spare */
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->wait_s, 51 * 60 - 15);
        assert_int_equal(t->sends, 1);
        rad_send(t, &t->client, 255);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 2);
        rad_send_spare(t, &t->client, 10, true);
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->wait_s, 51 * 60 - 15);
        rad_send_spare(t, &t->client, 255, true);
        break;

      case 6:                     /* A second before the first leaves */
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->wait_s, 61 * 60 - 15);
        g_now += (51 * 60 - 15 - 1) * 1000;
        rad_send_spare(t, &t->client, 10, true);
        break;

      case 7:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->wait_s, 1);
        assert_int_equal(t->sends, 2);
        g_now += 1000;
        rad_send_spare(t, &t->client, 10, true);
        break;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 3);
        rad_lora(&lora, 868900000, 125000, 12, 14);
        rad_configure(t, &t->client, &lora);
        break;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        rad_send_spare(t, &t->client, 40, true);
        break;

      case 10:                    /* Never, by the wait's 0 */
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_AIR_TIME);
        assert_int_equal(t->wait_s, 0);
        assert_int_equal(t->sends, 3);
        rad_send(t, &t->client, 40);
        break;

      case 11:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->air_us, 2236416);
        assert_int_equal(t->sends, 4);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_clear
 *
 * Description:
 *   While somebody else is sending, a packet waits, and nothing else is
 *   sent or set up; it goes once the channel is clear, and its air time is
 *   counted then.  On a channel busy for 4 s it is refused, and does not go
 *   later, once the channel is clear; it takes no air time.  The next
 *   packet goes.
 *
 ****************************************************************************/

static bool rad_clear(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->clear = 0;
        rad_send_bg(t, &t->client, 50);
        break;

      case 2:                     /* The clock stands: it waits on */
        if (t->looks < 3)
          {
            return false;
          }

        assert_true(t->bg_waiting);
        assert_int_equal(t->state.radios[0].air_ms, 0);
        rad_send(t, &t->client, 10);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_SENDING);
        rad_configure(t, &t->client, &lora);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_SENDING);
        assert_int_equal(t->sends, 0);
        t->clear = 1;
        break;

      case 5:
        if (t->bg_waiting || t->state.radios[0].air_ms == 0)
          {
            return false;
          }

        assert_int_equal(t->bg_status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 1);
        assert_int_equal(t->sent_len, 50);
        assert_int_equal(t->state.radios[0].air_ms, 642);
        t->clear = 0;
        t->looks = 0;
        rad_send_bg(t, &t->client, 20);
        break;

      case 6:
        if (t->looks < 1)
          {
            return false;
          }

        g_now   += 3999;          /* Not over yet */
        t->looks = 0;
        break;

      case 7:
        if (t->looks < 1)
          {
            return false;
          }

        assert_true(t->bg_waiting);
        g_now++;
        break;

      case 8:
        if (t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->bg_status, PNUT_STATUS_BUSY);
        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY);
        t->clear = 1;
        t->looks = 0;
        break;

      case 9:                     /* Two looks' time and more */
        if (t->ticks < 25)
          {
            return false;
          }

        assert_int_equal(t->looks, 0);
        assert_int_equal(t->sends, 1);
        assert_int_equal(t->state.radios[0].air_ms, 642);
        rad_send(t, &t->client, 10);
        break;

      case 10:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 2);
        assert_int_equal(t->sent_len, 10);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_clear_stops
 *
 * Description:
 *   A packet that waits for the channel is not sent once its reason is
 *   gone, and its caller is told why: the antenna switched to one it is
 *   too strong for, the region unset, airplane mode, between two looks and
 *   during one, the stream ended, the owner's choice changed.
 *
 ****************************************************************************/

static bool rad_clear_stops(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 868100000, 125000, 7, 14);
  switch (t->step)
    {
      case 0:
      case 16:
        if (t->step == 16)
          {
            if (t->bg_waiting || t->opened)
              {
                return false;
              }

            assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_NOT_OPEN);
          }

        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:                     /* Each of these: a packet that waits */
      case 4:
      case 7:
      case 14:
      case 17:
        if (!t->internal || t->state.region[0] == '\0' || !t->opened)
          {
            return false;
          }

        t->clear = 0;
        t->looks = 0;
        rad_send_bg(t, &t->client, 10);
        break;

      case 2:                     /* 3 dBi more, and 14 dBm is over 25 mW */
        if (t->looks < 1)
          {
            return false;
          }

        rad_set(t, "lora.antenna", "external");
        break;

      case 3:
        if (t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_POWER);
        rad_set(t, "lora.antenna", "internal");
        break;

      case 5:
        if (t->looks < 1)
          {
            return false;
          }

        rad_set(t, "region", "unset");
        break;

      case 6:
        if (t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_NO_PLAN);
        rad_set(t, "region", "EU868");
        break;

      case 8:
        if (t->looks < 1)
          {
            return false;
          }

        rad_airplane(t, true);
        break;

      case 9:                     /* Off the air at once */
      case 13:
        if (t->bg_waiting || t->opened)
          {
            return false;
          }

        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_AIRPLANE);
        rad_airplane(t, false);
        break;

      case 10:                    /* The same during a look */
        if (!t->opened)
          {
            return false;
          }

        t->block_clear = true;
        t->clear       = 1;
        rad_send_bg(t, &t->client, 10);
        break;

      case 11:
        if (!t->in_clear)
          {
            return false;
          }

        rad_airplane(t, true);
        break;

      case 12:
        if (!t->state.airplane)
          {
            return false;
          }

        assert_true(t->bg_waiting);
        t->block_clear = false;
        sem_post(&t->gate);
        break;

      case 15:
        if (t->looks < 1)
          {
            return false;
          }

        assert_int_equal(pnut_radio_open_cancel(&t->client, t->stream), 0);
        break;

      case 18:
        if (t->looks < 1)
          {
            return false;
          }

        rad_set(t, "lora.app", "off");
        break;

      case 19:
        if (t->bg_waiting || t->streaming || t->opened)
          {
            return false;
          }

        assert_int_equal(t->bg_status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_OFF);
        assert_int_equal(t->ended, PNUT_STATUS_DENIED);
        assert_int_equal(t->sends, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_clear_region
 *
 * Description:
 *   The region unset during a look at the channel, which is clear: the
 *   packet is not sent, and its caller, which keeps the radio, is told
 *   that there is no region.
 *
 ****************************************************************************/

static bool rad_clear_region(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->block_clear = true;
        rad_send_bg(t, &t->client, 10);
        break;

      case 2:
        if (!t->in_clear)
          {
            return false;
          }

        rad_set(t, "region", "unset");
        break;

      case 3:
        if (t->state.region[0] != '\0')
          {
            return false;
          }

        assert_true(t->bg_waiting);
        t->block_clear = false;
        sem_post(&t->gate);
        break;

      case 4:
        if (t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->sends, 0);
        assert_int_equal(t->bg_status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_NO_PLAN);
        assert_true(t->streaming);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_clear_late
 *
 * Description:
 *   A look that ends once the 4 s are over: the packet is refused as on a
 *   busy channel, clear as it was found, and takes no air time.
 *
 ****************************************************************************/

static bool rad_clear_late(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->block_clear = true;
        rad_send_bg(t, &t->client, 10);
        break;

      case 2:
        if (!t->in_clear)
          {
            return false;
          }

        g_now += 4000;
        t->block_clear = false;
        sem_post(&t->gate);
        break;

      case 3:
        if (t->bg_waiting)
          {
            return false;
          }

        assert_int_equal(t->sends, 0);
        assert_int_equal(t->looks, 1);
        assert_int_equal(t->bg_status, PNUT_STATUS_BUSY);
        assert_int_equal(t->bg_code, PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY);
        assert_int_equal(t->state.radios[0].air_ms, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_clear_driver
 *
 * Description:
 *   A driver that cannot look at the channel sends all the same; one whose
 *   look fails does not.
 *
 ****************************************************************************/

static bool rad_clear_driver(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        rad_lora(&lora, 869525000, 250000, 11, 22);
        rad_open(t, &t->client, &lora, 4);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->clear = -ENOSYS;
        rad_send(t, &t->client, 50);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->sends, 1);
        t->clear = -ETIMEDOUT;
        rad_send(t, &t->client, 50);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_INTERNAL);
        assert_int_equal(t->code, PNUT_RADIO_ERROR_CODE_FAILED);
        assert_int_equal(t->sends, 1);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_duty
 *
 * Description:
 *   Opened to listen on a duty cycle, the radio is set up so, and the
 *   topic says so; then, configured to listen always, that.
 *
 ****************************************************************************/

static bool rad_duty(FAR struct rad_s *t)
{
  pnut_radio_lora_t lora;

  if (t->waiting)
    {
      return false;
    }

  rad_lora(&lora, 869525000, 250000, 11, 22);
  switch (t->step)
    {
      case 0:
        rad_open_listen(t, &t->client, &lora, 4,
                        PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE, 20000,
                        100000);
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->listen,
                         PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE);
        assert_int_equal(t->listen_us, 20000);
        assert_int_equal(t->sleep_us, 100000);
        if (!t->state.radios[0].open)
          {
            return false;
          }

        assert_int_equal(t->state.radios[0].listen,
                         PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE);
        rad_configure(t, &t->client, &lora);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->listen, PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS);
        if (t->state.radios[0].listen !=
            PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS)
          {
            return false;
          }

        break;
    }

  return true;
}

/****************************************************************************
 * Name: rad_run
 ****************************************************************************/

static void rad_tick(FAR struct pnut_loop_s *loop,
                     FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  t->ticks++;

  /* Radio's settings are read first, where Settings is there */

  if (!t->no_settings &&
      !pnut_settings_cache_ready(&t->radio.settings.cache))
    {
      return;
    }

  if (t->step > t->last || !t->steps(t))
    {
      return;
    }

  t->ticks = 0;
  if (t->step++ == t->last)
    {
      pnut_loop_stop(loop, 0);
    }
}

static void rad_state(FAR struct pnut_radio_info_reader_s *reader,
                      FAR const pnut_radio_info_t *msg, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  t->state = *msg;
}

static int rad_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct rad_s *t = (FAR struct rad_s *)
    ((FAR uint8_t *)module - offsetof(struct rad_s, module));

  assert_int_equal(pnut_radio_info_subscribe(loop, rad_state, t,
                                             &t->reader), 0);
  assert_int_equal(pnut_airplane_mode_advertise(loop, &t->airplane), 0);
  assert_int_equal(pnut_radio_connect(loop, RADIO_SERVICE, NULL, NULL,
                                      &t->client), 0);
  assert_int_equal(pnut_radio_connect(loop, RADIO_SERVICE, NULL, NULL,
                                      &t->other), 0);
  assert_int_equal(pnut_settings_connect(loop, SETTINGS_SERVICE, NULL, NULL,
                                         &t->set), 0);
  assert_int_equal(pnut_timer_start(loop, 20, 20, rad_tick, t, NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void rad_stop_module(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct rad_s *t = (FAR struct rad_s *)
    ((FAR uint8_t *)module - offsetof(struct rad_s, module));

  pnut_radio_info_unsubscribe(&t->reader);
  pnut_topic_unadvertise(t->airplane);
  pnut_radio_disconnect(&t->client);
  pnut_radio_disconnect(&t->other);
  pnut_settings_disconnect(&t->set);
}

/* Service states runs before Radio asks it */

static int rad_states_start(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct rad_s *t = (FAR struct rad_s *)
    ((FAR uint8_t *)module - offsetof(struct rad_s, states_module));

  assert_int_equal(pnut_services_serve(loop, RADIO_STATES, 0, &g_states, t,
                                       &t->states), 0);
  pnut_module_ready(module);
  return 0;
}

static void rad_states_stop(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct rad_s *t = (FAR struct rad_s *)
    ((FAR uint8_t *)module - offsetof(struct rad_s, states_module));

  pnut_services_close(&t->states);
}

static void rad_timeout(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct rad_s *t = arg;

  /* A job held is let go, or the loop would wait for its worker */

  t->block_open    = false;
  t->block_clear   = false;
  t->block_antenna = false;
  t->block         = false;
  sem_post(&t->gate);
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* Radio's settings are the radios program's */

static int rad_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = "radios";
  return OK;
}

static bool rad_runs(FAR void *arg, FAR const char *program,
                     FAR const char *service)
{
  return strcmp(program, "radios") == 0;
}

/* Radio's settings as a phone keeps them, written before Settings starts:
 * pnut.SettingsFile's entries
 */

static void rad_keep(FAR struct rad_s *t, FAR const char *region,
                     FAR const char *app, FAR const char *antenna)
{
  FAR const char * const values[3][2] =
  {
    { "region", region },
    { "lora.app", app },
    { "lora.antenna", antenna }
  };

  pnut_settings_entry_t entry;
  pb_ostream_t stream;
  uint8_t data[256];
  char path[96];
  FAR FILE *f;
  int i;

  stream = pb_ostream_from_buffer(data, sizeof(data));
  for (i = 0; i < 3; i++)
    {
      if (values[i][1] == NULL)
        {
          continue;
        }

      memset(&entry, 0, sizeof(entry));
      strlcpy(entry.key, values[i][0], sizeof(entry.key));
      entry.has_value         = true;
      entry.value.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
      strlcpy(entry.value.value.text, values[i][1],
              sizeof(entry.value.value.text));
      assert_true(pb_encode_tag(&stream, PB_WT_STRING, 1));
      assert_true(pb_encode_submessage(&stream, PNUT_SETTINGS_ENTRY_FIELDS,
                                       &entry));
    }

  snprintf(path, sizeof(path), "%s/%s.pb", t->sdir,
           PNUT_RADIO_SETTINGS_OWNER);
  f = fopen(path, "w");
  assert_non_null(f);
  assert_int_equal(fwrite(data, 1, stream.bytes_written, f),
                   stream.bytes_written);
  assert_int_equal(fclose(f), 0);
}

/* A test's steps, on a phone whose settings hold a region, a choice and an
 * antenna already (NULL: as they start)
 */

static void rad_run_as(rad_step_t steps, int last, FAR const char *region,
                       FAR const char *app, FAR const char *antenna,
                       bool no_settings)
{
  static const struct settings_limits_s limits =
  {
    .owners   = 4,
    .per_owner = 16,
    .secrets  = 2,
  };

  FAR struct rad_s *t = calloc(1, sizeof(*t));
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;
  struct radio_config_s rconfig;
  char cmd[96];
  int ret;

  assert_non_null(t);
  t->steps = steps;
  t->last  = last;
  t->who   = MESH;
  t->clear = 1;
  t->permitted   = true;
  t->no_settings = no_settings;
  pthread_mutex_init(&t->lock, NULL);
  assert_int_equal(sem_init(&t->gate, 0, 0), 0);
  assert_int_equal(pipe(t->pipe), 0);
  assert_int_equal(fcntl(t->pipe[0], F_SETFL, O_NONBLOCK), 0);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-radio-%d", (int)getpid());
  snprintf(t->sdir, sizeof(t->sdir), "%s/s", t->dir);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  assert_int_equal(system(cmd), 0);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  assert_int_equal(mkdir(t->sdir, 0700), 0);
  rad_keep(t, region, app, antenna);

  strlcpy(t->part.name, "lora", sizeof(t->part.name));
  strlcpy(t->part.device, "/dev/fake_lora", sizeof(t->part.device));
  strlcpy(t->part.antenna, "/dev/fake_ant", sizeof(t->part.antenna));
  t->part.min_hz        = 863000000;
  t->part.max_hz        = 870000000;
  t->part.min_dbm       = -9;
  t->part.max_dbm       = 22;
  t->part.internal_cdbi = 0;
  t->part.external_cdbi = 300;

  pnut_loop_defaults(&config);
  config.rundir  = t->dir;
  config.fds    += 16;            /* Four programs' in one loop */
  config.workers = 1;
  config.jobs    = 2;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = t->sdir;
  sconfig.limits = limits;
  sconfig.delay  = 20;
  sconfig.who    = rad_who;
  sconfig.runs   = rad_runs;
  settings_init(&t->settings, &sconfig);
  if (!no_settings)
    {
      assert_int_equal(pnut_module_add(t->loop, &t->settings.module), 0);
    }

  t->states_module.name  = "test-states";
  t->states_module.start = rad_states_start;
  t->states_module.stop  = rad_states_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->states_module), 0);

  memset(&rconfig, 0, sizeof(rconfig));
  rconfig.ops  = &g_fake;
  rconfig.arg  = t;
  rconfig.part = &t->part;
  rconfig.services = RADIO_STATES;
  rconfig.now  = fake_now;
  radio_init(&t->radio, &rconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->radio.module), 0);

  t->module.name  = "test";
  t->module.start = rad_start;
  t->module.stop  = rad_stop_module;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  pnut_timer_start(t->loop, 10000, 0, rad_timeout, t, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  radio_deinit(&t->radio);
  settings_deinit(&t->settings);
  assert_int_equal(ret, 0);
  assert_int_equal(t->step, last + 1);
  assert_false(t->opened);
  assert_int_equal(t->bad, 0);
  sem_destroy(&t->gate);
  close(t->pipe[0]);
  close(t->pipe[1]);
  pthread_mutex_destroy(&t->lock);
  assert_int_equal(system(cmd), 0);
  free(t);
}

/* A phone whose owner confirmed Europe and chose MESH */

static void rad_run(rad_step_t steps, int last)
{
  rad_run_as(steps, last, "EU868", MESH, NULL, false);
}

static void test_radio_listen(void **state)
{
  rad_run(rad_listen, 3);
}

static void test_radio_one_caller(void **state)
{
  rad_run(rad_one_caller, 7);
}

static void test_radio_cancel_early(void **state)
{
  rad_run(rad_cancel_early, 2);
}

static void test_radio_cancel_again(void **state)
{
  rad_run_as(rad_cancel_again, 5, "EU868", "off", NULL, false);
}

static void test_radio_rules(void **state)
{
  rad_run(rad_rules, 16);
}

static void test_radio_slow_reader(void **state)
{
  rad_run(rad_slow_reader, 3);
}

static void test_radio_airplane(void **state)
{
  rad_run(rad_airplane_mode, 4);
}

static void test_radio_antenna(void **state)
{
  rad_run(rad_antenna, 5);
  rad_run_as(rad_antenna_kept, 0, "EU868", MESH, "external", false);
}

static void test_radio_mid_send(void **state)
{
  rad_run(rad_mid_send, 12);
}

static void test_radio_failures(void **state)
{
  rad_run(rad_failures, 4);
}

static void test_radio_choice(void **state)
{
  rad_run_as(rad_choice, 19, NULL, NULL, NULL, false);
}

static void test_radio_choice_opening(void **state)
{
  rad_run(rad_choice_opening, 7);
}

static void test_radio_choice_ready(void **state)
{
  rad_run(rad_choice_ready, 7);
}

static void test_radio_not_yet(void **state)
{
  rad_run(rad_not_yet, 3);
}

static void test_radio_no_settings(void **state)
{
  rad_run_as(rad_no_settings, 1, "EU868", MESH, NULL, true);
}

static void test_radio_region_kept(void **state)
{
  rad_run_as(rad_region_kept, 2, "EU868", MESH, NULL, false);
  rad_run_as(rad_region_auto, 2, "auto", MESH, NULL, false);
}

static void test_radio_air_again(void **state)
{
  rad_run(rad_air_again, 9);
}

static void test_radio_half(void **state)
{
  rad_run(rad_half, 11);
}

static void test_radio_clear(void **state)
{
  rad_run(rad_clear, 10);
}

static void test_radio_clear_stops(void **state)
{
  rad_run(rad_clear_stops, 19);
}

static void test_radio_clear_region(void **state)
{
  rad_run(rad_clear_region, 4);
}

static void test_radio_clear_late(void **state)
{
  rad_run(rad_clear_late, 3);
}

static void test_radio_clear_driver(void **state)
{
  rad_run(rad_clear_driver, 3);
}

static void test_radio_duty(void **state)
{
  rad_run(rad_duty, 2);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_radio_listen),
    cmocka_unit_test(test_radio_one_caller),
    cmocka_unit_test(test_radio_cancel_early),
    cmocka_unit_test(test_radio_cancel_again),
    cmocka_unit_test(test_radio_rules),
    cmocka_unit_test(test_radio_slow_reader),
    cmocka_unit_test(test_radio_airplane),
    cmocka_unit_test(test_radio_antenna),
    cmocka_unit_test(test_radio_mid_send),
    cmocka_unit_test(test_radio_failures),
    cmocka_unit_test(test_radio_choice),
    cmocka_unit_test(test_radio_choice_opening),
    cmocka_unit_test(test_radio_choice_ready),
    cmocka_unit_test(test_radio_not_yet),
    cmocka_unit_test(test_radio_no_settings),
    cmocka_unit_test(test_radio_region_kept),
    cmocka_unit_test(test_radio_air_again),
    cmocka_unit_test(test_radio_half),
    cmocka_unit_test(test_radio_clear),
    cmocka_unit_test(test_radio_clear_stops),
    cmocka_unit_test(test_radio_clear_region),
    cmocka_unit_test(test_radio_clear_late),
    cmocka_unit_test(test_radio_clear_driver),
    cmocka_unit_test(test_radio_duty),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}
