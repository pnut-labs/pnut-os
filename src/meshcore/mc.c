/****************************************************************************
 * pnut-os/src/meshcore/mc.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider's life (RFC 0039).  It is ready as soon as its loop
 * runs: neither the layer nor Radio, nor an identity not made yet, may keep
 * the firmware on trial after an update from being confirmed (RFC 0013).
 *
 * With the layer: attach; the owner's key checked, and its public one made,
 * on the worker; the owner's node told; the channels and the nodes read;
 * then the orders.  Without an identity, the orders alone: it makes one only
 * when it is ordered to.  Whatever happens to the layer ends in one place,
 * mc_lost(), and begins again with Attach.
 *
 * With Radio: its client is there only while the provider is ordered to run
 * and knows what it needs, and the radio is asked for until it is open.
 *
 * What waits for a time has a moment in due[], and one timer serves them
 * all.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/node.h>
#include <pnut/worker.h>

#include "mc.h"
#include "mc_queue.h"
#include "mc_text.h"
#include "mc_traffic.h"
#include "mc_utf8.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC_LAYER         "mesh-provider"
#define MC_RADIO         "radio"
#define MC_RADIO_NAME    "lora"   /* As Board calls it */
#define MC_NETWORK       "MeshCore"
#define MC_TAG           "MC"

/* A name made of the key ("M-7F3A"), and what stands after a name in a
 * channel's text
 */

#define MC_NAME_MADE     (MC_ADVERT_KEY_NAME - 1)
#define MC_NAME_END      2

/* Orders the layer may send before the provider has taken any in */

#define MC_CREDIT        8

/* Packets Radio may push: as many as it keeps for a slow reader */

#define MC_PACKETS       8

/* Times, in seconds.  A call; one that is answered once it is on flash; the
 * first wait after a failure, and the longest; the one after a refusal that
 * asking again will hardly change.
 */

#define MC_CALL_S        10
#define MC_FLASH_S       60
#define MC_WAIT_S        1
#define MC_WAIT_MAX_S    30
#define MC_REFUSED_S     60
#define MC_ASKED_MAX_S   3600     /* As long as a refusal may ask for */

/* Radio's.  A send waits for a clear channel, 4 s, and for a packet being
 * heard, up to 5 s; then the packet's own time, 3.3 s at most with a preset
 * of MeshCore's.
 */

#define MC_OPEN_S        10
#define MC_SEND_S        14
#define MC_RADIO_S       30       /* After a failure of the radio */

/* Keys made, at most, until one is not MeshCore's own */

#define MC_MAKE_TRIES    32

/* What became of an order, and why, by their names in the interface */

#define MC_RESULT(name)  PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_ ## name
#define MC_REASON(name)  PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_ ## name

/* What to learn from the layer or tell it, in this order */

#define MC_TODO_OWN      0x01     /* Tell of the owner's node */
#define MC_TODO_CHANNELS 0x02     /* Read the channels */
#define MC_TODO_LIST     0x04     /* Tell which they are */
#define MC_TODO_NODES    0x08     /* Read the nodes */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The works of this file: the owner's secret key, and the public one made of
 * it
 */

struct mc_public_s
{
  int ret;
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
};

/* ... and a new pair of them, from random numbers */

struct mc_make_s
{
  CODE int (*random)(FAR void *buf, size_t len);
  int ret;
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void mc_go_on(FAR struct mc_s *mc);
static void mc_link(FAR struct mc_s *mc);
static void mc_radio_go(FAR struct mc_s *mc);
static void mc_radio_ask(FAR struct mc_s *mc);
static void mc_tune(FAR struct mc_s *mc);
static void mc_reports(FAR struct mc_s *mc);
static void mc_task_add(FAR struct mc_s *mc, uint8_t kind, uint32_t order,
                        FAR const char *channel);
static void mc_task_next(FAR struct mc_s *mc);
static void mc_task_end(FAR struct mc_s *mc, uint8_t result, uint8_t reason,
                        FAR const char *channel);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* An operation of what is heard and sent, if there is one */

#define MC_TELL(mc, op, ...) \
  do \
    { \
      if ((mc)->ops != NULL && (mc)->ops->op != NULL) \
        { \
          (mc)->ops->op((mc)->config.arg, ##__VA_ARGS__); \
        } \
    } \
  while (0)

/* Seconds as ms: the tests' are shorter */

static uint32_t mc_ms(FAR struct mc_s *mc, uint32_t seconds)
{
  return seconds * mc->config.second;
}

/* The seconds that a refusal says to wait: one at least, and never more than
 * can be counted in ms
 */

static uint32_t mc_asked(FAR const pnut_error_t *err)
{
  return err->wait_s == 0 ? MC_WAIT_S :
         err->wait_s < MC_ASKED_MAX_S ? err->wait_s : MC_ASKED_MAX_S;
}

/****************************************************************************
 * Name: mc_arm, mc_due, mc_undue
 *
 * Description:
 *   mc_due() has something done in some seconds, in the place of an earlier
 *   word on it; mc_undue() not at all.  The timer is set for the first of
 *   them.
 *
 ****************************************************************************/

static void mc_expired(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg);

static void mc_arm(FAR struct mc_s *mc)
{
  uint64_t first = 0;
  uint64_t now = mc_now(mc);
  int ret;
  int i;

  if (mc->timer != NULL)
    {
      pnut_timer_cancel(mc->module.loop, mc->timer);
      mc->timer = NULL;
    }

  for (i = 0; i < MC_DUES; i++)
    {
      if (mc->due[i] != 0 && (first == 0 || mc->due[i] < first))
        {
          first = mc->due[i];
        }
    }

  if (first == 0)
    {
      return;
    }

  ret = pnut_timer_start(mc->module.loop,
                         first > now ? (uint32_t)(first - now) : 0, 0,
                         mc_expired, mc, &mc->timer);
  if (ret < 0)
    {
      mc->timer = NULL;
      pnut_log(&mc->module, PNUT_LOG_ERROR, "No timer: %d", ret);
    }
}

static void mc_due(FAR struct mc_s *mc, int what, uint32_t seconds)
{
  mc->due[what] = mc_now(mc) + mc_ms(mc, seconds);
  mc_arm(mc);
}

static void mc_undue(FAR struct mc_s *mc, int what)
{
  mc->due[what] = 0;
}

static void mc_expired(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  uint64_t now = mc_now(mc);
  bool due[MC_DUES];
  int i;

  mc->timer = NULL;
  for (i = 0; i < MC_DUES; i++)
    {
      due[i] = mc->due[i] != 0 && mc->due[i] <= now;
      if (due[i])
        {
          mc->due[i] = 0;
        }
    }

  if (due[MC_DUE_LINK])
    {
      mc_link(mc);
    }

  if (due[MC_DUE_CHANNELS])
    {
      mc_go_on(mc);
    }

  if (due[MC_DUE_REPORT])
    {
      mc_reports(mc);
    }

  if (due[MC_DUE_RADIO])
    {
      mc_radio_go(mc);
      mc_radio_ask(mc);
    }

  if (due[MC_DUE_TUNE])
    {
      mc_tune(mc);
    }

  mc_arm(mc);
}

/****************************************************************************
 * Name: mc_choked
 *
 * Description:
 *   Whether a refusal is the library's own: a service has left as many calls
 *   on this connection without an answer as it takes, and is given no other
 *   one until it answers them, or the connection ends.
 *
 ****************************************************************************/

static bool mc_choked(int status, uint32_t code)
{
  return status == PNUT_STATUS_BUSY && code == 0;
}

/****************************************************************************
 * Name: mc_wait
 *
 * Description:
 *   How long to wait after a failure, in seconds: twice as long as after the
 *   last, unless that one is more than a minute ago.
 *
 ****************************************************************************/

static uint32_t mc_wait(FAR struct mc_s *mc, FAR struct mc_wait_s *wait)
{
  uint64_t now = mc_now(mc);

  if (wait->s == 0 || now - wait->last > mc_ms(mc, 60))
    {
      wait->s = MC_WAIT_S;
    }
  else
    {
      wait->s = wait->s < MC_WAIT_MAX_S / 2 ? 2 * wait->s : MC_WAIT_MAX_S;
    }

  wait->last = now;
  return wait->s;
}

/****************************************************************************
 * Name: mc_later
 *
 * Description:
 *   A call to the layer could not be made, or failed: go on from there after
 *   a while.  Not when the connection was lost in it, which may end the
 *   session within any call: it begins anew by itself.
 *
 ****************************************************************************/

static uint32_t mc_later(FAR struct mc_s *mc)
{
  uint32_t wait_s = 0;

  if (mc->state != MC_AWAY)
    {
      wait_s = mc_wait(mc, &mc->wait);
      mc_due(mc, MC_DUE_LINK, wait_s);
    }

  return wait_s;
}

/****************************************************************************
 * Name: mc_work_next, mc_work_run, mc_work_done
 *
 * Description:
 *   The next work to the worker, if it does nothing; the first kind first.
 *   It is copied to a place of its own, so that those waiting may be dropped
 *   while it runs.
 *
 ****************************************************************************/

static void mc_work_run(FAR void *arg)
{
  FAR struct mc_work_s *work = arg;

  work->run(work->body.bytes);
}

static int mc_work_next(FAR struct mc_s *mc);

static void mc_work_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct mc_work_s *work = arg;
  FAR struct mc_s *mc = (FAR struct mc_s *)
    ((FAR char *)work - offsetof(struct mc_s, work));

  if (!work->dropped)
    {
      work->done(mc, work->body.bytes);
    }

  pnut_wipe(work, sizeof(*work));
  mc_work_next(mc);
}

static int mc_work_next(FAR struct mc_s *mc)
{
  FAR struct mc_works_s *works;
  int ret;

  works = &mc->works[mc->works[0].count > 0 ? 0 : 1];
  if (mc->work.used || works->count == 0)
    {
      return OK;
    }

  mc->work      = works->works[0];
  mc->work.used = true;
  works->count--;
  memmove(&works->works[0], &works->works[1],
          works->count * sizeof(works->works[0]));
  pnut_wipe(&works->works[works->count], sizeof(works->works[0]));

  ret = pnut_job_submit(mc->module.loop, mc_work_run, mc_work_done,
                        &mc->work);
  if (ret < 0)
    {
      /* Without a worker: the loop has room for more jobs than this one */

      pnut_log(&mc->module, PNUT_LOG_ERROR, "No work done: %d", ret);
      pnut_wipe(&mc->work, sizeof(mc->work));
    }

  return ret;
}

/* A work's place, among those of its kind that wait.  This file's own are of
 * the first kind, and have a place more.
 */

static int mc_work_add(FAR struct mc_s *mc, int kind, bool own,
                       mc_work_run_t run, mc_work_done_t done,
                       FAR const void *body, size_t len)
{
  FAR struct mc_works_s *works = &mc->works[kind];
  FAR struct mc_work_s *work;

  if (len > sizeof(work->body))
    {
      return -EINVAL;
    }

  if (works->count >= (own ? MC_WORKS + 1 : MC_WORKS))
    {
      return -EBUSY;
    }

  work = &works->works[works->count++];
  memset(work, 0, sizeof(*work));
  work->own  = own;
  work->run  = run;
  work->done = done;
  memcpy(work->body.bytes, body, len);
  return mc_work_next(mc);
}

/* All of them dropped, or all but this file's own */

static void mc_work_drop(FAR struct mc_s *mc, bool all)
{
  FAR struct mc_works_s *works;
  int kept;
  int kind;
  int i;

  for (kind = 0; kind < 2; kind++)
    {
      works = &mc->works[kind];
      for (i = 0, kept = 0; i < works->count; i++)
        {
          if (works->works[i].own && !all)
            {
              works->works[kept++] = works->works[i];
            }
        }

      pnut_wipe(&works->works[kept],
                (MC_WORKS + 1 - kept) * sizeof(works->works[0]));
      works->count = kept;
    }

  if (all || !mc->work.own)
    {
      mc->work.dropped = true;
    }
}

/****************************************************************************
 * Name: mc_radio_tell
 *
 * Description:
 *   Whoever sends is told that the radio is on, or is not any more.
 *
 ****************************************************************************/

static void mc_radio_tell(FAR struct mc_s *mc, bool on)
{
  if (on || mc->radio_told)
    {
      mc->radio_told = on;
      MC_TELL(mc, radio, on);
    }
}

/****************************************************************************
 * Name: mc_radio_rest
 *
 * Description:
 *   The radio given back, with the connection its stream is on.  A packet on
 *   its way gets no answer any more, and whoever sent it is told so.
 *
 ****************************************************************************/

static void mc_radio_rest(FAR struct mc_s *mc)
{
  bool sending = mc->sending;

  if (mc->radio_state == MC_RADIO_REST)
    {
      return;
    }

  mc->radio_state = MC_RADIO_REST;
  mc->radio_asked = false;
  mc->by_choice   = false;
  mc->by_setup    = false;
  mc->sending     = false;
  mc->tuning      = false;
  mc_undue(mc, MC_DUE_RADIO);
  mc_undue(mc, MC_DUE_TUNE);
  pnut_radio_disconnect(&mc->radio);

  mc_radio_tell(mc, false);
  if (sending)
    {
      MC_TELL(mc, answer, MC_QUEUE_NO_ANSWER, 0, 0);
    }
}

/****************************************************************************
 * Name: mc_radio_off, mc_radio_not_open
 *
 * Description:
 *   The radio is not open any more, for no wish of ours: what is under way
 *   goes on, and it is opened again after a while.
 *
 *   mc_radio_not_open() is for a refusal of Radio's that says so, though the
 *   stream has not ended: it will not end by itself.
 *
 ****************************************************************************/

static void mc_radio_off(FAR struct mc_s *mc)
{
  mc->radio_state = MC_RADIO_OPENING;
  mc_undue(mc, MC_DUE_TUNE);
  if (pnut_client_connected(mc->radio.client))
    {
      mc_due(mc, MC_DUE_RADIO, mc_wait(mc, &mc->radio_wait));
    }

  mc_radio_tell(mc, false);
}

static bool mc_radio_not_open(FAR struct mc_s *mc, uint32_t code)
{
  if (code != PNUT_RADIO_ERROR_CODE_NOT_OPEN ||
      mc->radio_state != MC_RADIO_ON)
    {
      return false;
    }

  pnut_radio_open_cancel(&mc->radio, mc->radio_stream);
  mc_radio_off(mc);
  return true;
}

/****************************************************************************
 * Name: mc_radio_silent
 *
 * Description:
 *   Radio said nothing to Open or to Configure, and nobody knows what it
 *   did; or it left so many calls without an answer that it takes no more.
 *   Its connection is closed, which ends whatever it opened, and gives back
 *   the call that an Open without an answer holds; the radio is opened on
 *   another after a while.
 *
 ****************************************************************************/

static void mc_radio_silent(FAR struct mc_s *mc)
{
  if (!mc->radio_silent)
    {
      mc->radio_silent = true;
      pnut_log(&mc->module, PNUT_LOG_WARNING,
               "Radio says nothing: asked anew until it does");
    }

  mc_radio_rest(mc);
  mc_due(mc, MC_DUE_RADIO, mc_wait(mc, &mc->radio_wait));
}

/****************************************************************************
 * Name: mc_setup, mc_untuned
 *
 * Description:
 *   What the owner's settings ask of the radio; whether that is another
 *   thing than what it has.
 *
 ****************************************************************************/

static bool mc_setup(FAR struct mc_s *mc, FAR struct mc_tuned_s *setup)
{
  setup->preset      = mc_preset_find(mc->settings.values.preset);
  setup->coding_rate = mc->settings.values.coding_rate;
  setup->power       = mc->settings.values.power;
  return setup->preset != NULL;
}

static bool mc_untuned(FAR struct mc_s *mc, FAR struct mc_tuned_s *setup)
{
  return mc_setup(mc, setup) &&
         (setup->preset != mc->tuned.preset ||
          setup->coding_rate != mc->tuned.coding_rate ||
          setup->power != mc->tuned.power);
}

/****************************************************************************
 * Name: mc_tune, mc_tune_done
 *
 * Description:
 *   The radio set up as the settings say now, once no send is under way.
 *   For that while it is off for whoever sends.
 *
 ****************************************************************************/

static void mc_tune_done(FAR struct pnut_radio_client_s *client, int status,
                         FAR const pnut_radio_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  uint32_t code = err != NULL ? err->code : 0;

  mc->tuning = false;
  if (mc->radio_state != MC_RADIO_ON ||
      !pnut_client_connected(client->client) || mc_radio_not_open(mc, code))
    {
      return;
    }

  if (status == PNUT_STATUS_TIMEOUT || mc_choked(status, code))
    {
      mc_radio_silent(mc);
      return;
    }

  if (status == PNUT_STATUS_OK)
    {
      mc->tuned  = mc->tune;
      mc->preset = mc->tuned.preset;
      pnut_log(&mc->module, PNUT_LOG_INFO, "The radio set up anew: %s",
               mc->preset->name);
    }
  else if (code == PNUT_RADIO_ERROR_CODE_SENDING)
    {
      mc_due(mc, MC_DUE_TUNE, MC_WAIT_S);
    }
  else
    {
      if (!mc->tune_refused)
        {
          mc->tune_refused = true;
          pnut_log(&mc->module, PNUT_LOG_WARNING,
                   "The radio does not take the settings: status %d, "
                   "code %lu", status, (unsigned long)code);
        }

      mc_due(mc, MC_DUE_TUNE, MC_RADIO_S);
    }

  mc_tune(mc);
}

static void mc_tune(FAR struct mc_s *mc)
{
  pnut_radio_configure_request_t in;

  if (mc->radio_state != MC_RADIO_ON || mc->sending || mc->tuning)
    {
      return;
    }

  if (mc->due[MC_DUE_TUNE] == 0 && mc_untuned(mc, &mc->tune))
    {
      mc_radio_tell(mc, false);

      memset(&in, 0, sizeof(in));
      strlcpy(in.radio, MC_RADIO_NAME, sizeof(in.radio));
      in.has_lora = true;
      in.listen   = PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS;
      mc_preset_lora(mc->tune.preset, mc->tune.coding_rate, mc->tune.power,
                     &in.lora);
      if (pnut_radio_configure(&mc->radio, &in, mc_ms(mc, MC_OPEN_S),
                               mc_tune_done, mc) >= 0)
        {
          mc->tuning = true;
          return;
        }

      mc_due(mc, MC_DUE_TUNE, MC_WAIT_S);
    }

  if (mc->radio_state == MC_RADIO_ON && !mc->radio_told)
    {
      mc_radio_tell(mc, true);
    }
}

/****************************************************************************
 * Name: mc_radio_item, mc_radio_opened, mc_radio_ask
 *
 * Description:
 *   The radio asked for, open, and what it hears.  Refused, it is asked for
 *   again: when that is depends on why.
 *
 ****************************************************************************/

static void mc_radio_item(FAR struct pnut_radio_client_s *client, int status,
                          FAR const pnut_radio_packet_t *item, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  if (status == PNUT_STATUS_OK)
    {
      pnut_radio_open_credit(client, mc->radio_stream, 1);
      MC_TELL(mc, heard, item);
      return;
    }

  pnut_log(&mc->module, PNUT_LOG_INFO, "The radio is not ours now: %s",
           pnut_status_name(status));
  mc->by_choice = status == PNUT_STATUS_DENIED;
  mc_radio_off(mc);
}

static void mc_radio_opened(FAR struct pnut_radio_client_s *client,
                            int status, FAR const pnut_error_t *err,
                            FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  uint32_t code = err != NULL ? err->code : 0;
  uint32_t wait_s = 0;

  mc->radio_asked = false;
  if (status == PNUT_STATUS_OK)
    {
      mc->radio_state  = MC_RADIO_ON;
      mc->radio_code   = 0;
      mc->radio_silent = false;
      mc->tuned        = mc->tune;
      mc->preset       = mc->tuned.preset;
      pnut_log(&mc->module, PNUT_LOG_INFO, "On the air: %s",
               mc->preset->name);
      mc_tune(mc);
      return;
    }

  if (!pnut_client_connected(client->client))
    {
      return;
    }

  if (status == PNUT_STATUS_TIMEOUT || mc_choked(status, code))
    {
      mc_radio_silent(mc);
      return;
    }

  switch (code)
    {
      case PNUT_RADIO_ERROR_CODE_NOT_YET:
        wait_s = mc_asked(err);
        break;

      case PNUT_RADIO_ERROR_CODE_NONE:
        wait_s = mc_wait(mc, &mc->radio_wait);
        break;

      case PNUT_RADIO_ERROR_CODE_OFF:
      case PNUT_RADIO_ERROR_CODE_BUSY:
      case PNUT_RADIO_ERROR_CODE_PERMISSION:
        mc->by_choice = true;
        wait_s = mc_wait(mc, &mc->radio_wait);
        break;

      default:
        mc->by_setup = true;
        wait_s = MC_RADIO_S;
        if (mc->radio_code != code)
          {
            pnut_log(&mc->module, PNUT_LOG_WARNING,
                     "The radio does not open: %s", err->text);
          }
        break;
    }

  mc->radio_code = code;
  mc_due(mc, MC_DUE_RADIO, wait_s);
}

static void mc_radio_ask(FAR struct mc_s *mc)
{
  pnut_radio_open_request_t in;

  if (mc->radio_state != MC_RADIO_OPENING || mc->radio_asked ||
      !pnut_client_connected(mc->radio.client))
    {
      return;
    }

  mc_undue(mc, MC_DUE_RADIO);
  mc->by_choice = false;
  mc->by_setup  = !mc_setup(mc, &mc->tune);
  if (mc->by_setup)
    {
      /* Settings gives none but those it was told of */

      pnut_log(&mc->module, PNUT_LOG_ERROR, "No preset of that name");
      return;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.radio, MC_RADIO_NAME, sizeof(in.radio));
  in.has_lora = true;
  in.listen   = PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS;
  mc_preset_lora(mc->tune.preset, mc->tune.coding_rate, mc->tune.power,
                 &in.lora);
  mc->radio_asked = true;
  if (pnut_radio_open(&mc->radio, &in, MC_PACKETS, mc_ms(mc, MC_OPEN_S),
                      mc_radio_opened, mc_radio_item, mc,
                      &mc->radio_stream) < 0)
    {
      mc->radio_asked = false;
      mc_due(mc, MC_DUE_RADIO, mc_wait(mc, &mc->radio_wait));
    }
}

/****************************************************************************
 * Name: mc_radio_state, mc_radio_go
 *
 * Description:
 *   mc_radio_go() has a client of Radio's while the radio is wanted, and it
 *   is asked for as the client connects: ordered to run, with all that is to
 *   be known read.
 *
 ****************************************************************************/

static void mc_radio_state(FAR struct pnut_radio_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  /* What was under way has had its answer by now */

  if (connected)
    {
      mc_radio_ask(mc);
    }
}

static void mc_radio_go(FAR struct mc_s *mc)
{
  int ret;

  if (mc->radio_state != MC_RADIO_REST || !mc->running || !mc->learnt ||
      !mc->settled)
    {
      return;
    }

  ret = pnut_radio_connect(mc->module.loop, MC_RADIO, mc_radio_state, mc,
                           &mc->radio);
  if (ret < 0)
    {
      pnut_log(&mc->module, PNUT_LOG_ERROR, "No client of Radio: %d", ret);
      mc_due(mc, MC_DUE_RADIO, MC_RADIO_S);
      return;
    }

  mc->radio_state = MC_RADIO_OPENING;
}

/****************************************************************************
 * Name: mc_radio_said, mc_time_said, mc_settings_said
 *
 * Description:
 *   The topics radio and time, and the owner's settings.
 *
 ****************************************************************************/

static void mc_radio_said(FAR struct pnut_radio_info_reader_s *reader,
                          FAR const pnut_radio_info_t *msg, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->allowed = msg->region[0] != '\0' && !msg->airplane;
  MC_TELL(mc, allowed, mc->allowed);

  /* Each word of it counts, also one that says what the last said: the
   * owner's choice itself is not in it
   */

  if (mc->by_choice)
    {
      mc->radio_wait.s = 0;
      mc_radio_ask(mc);
    }
}

static void mc_time_said(FAR struct pnut_time_change_reader_s *reader,
                         FAR const pnut_time_change_t *msg, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->clock = msg->source == PNUT_TIME_INFO_SOURCE_OWNER ||
              msg->source == PNUT_TIME_INFO_SOURCE_NETWORK ||
              msg->source == PNUT_TIME_INFO_SOURCE_NTP ||
              msg->source == PNUT_TIME_INFO_SOURCE_GNSS;
  MC_TELL(mc, clock, mc->clock);
}

static void mc_settings_said(FAR struct pnut_settings_cache_s *cache,
                             int index, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->settled = true;
  MC_TELL(mc, settings);
  mc_radio_go(mc);
  if (mc->by_setup)
    {
      mc_radio_ask(mc);
    }

  mc->tune_refused = false;       /* Of the settings before */
  mc_undue(mc, MC_DUE_TUNE);
  mc_tune(mc);
}

/****************************************************************************
 * Name: mc_forget
 *
 * Description:
 *   Nothing of the owner's stays: the keys wiped, and all that was learnt.
 *
 ****************************************************************************/

static void mc_forget(FAR struct mc_s *mc)
{
  mc->identity = false;
  pnut_wipe(mc->secret, sizeof(mc->secret));
  pnut_wipe(mc->pub, sizeof(mc->pub));
  memset(mc->name, 0, sizeof(mc->name));
  pnut_wipe(mc->channels, sizeof(mc->channels));
  mc->nchannels = 0;
  pnut_wipe(&mc->added, sizeof(mc->added));
  pnut_wipe(mc->made, sizeof(mc->made));
  pnut_wipe(mc->made_pub, sizeof(mc->made_pub));
  memset(&mc->list, 0, sizeof(mc->list));
  if (mc->table != NULL)
    {
      mc_peers_clear(&mc->peers);
    }
}

/****************************************************************************
 * Name: mc_lost
 *
 * Description:
 *   The layer is gone, or a session with it is over, whatever was under way:
 *   the one way back to the beginning.
 *
 ****************************************************************************/

static void mc_lost(FAR struct mc_s *mc)
{
  mc_work_drop(mc, true);
  MC_TELL(mc, stop);
  mc_radio_rest(mc);

  mc_undue(mc, MC_DUE_LINK);
  mc_undue(mc, MC_DUE_CHANNELS);
  mc_undue(mc, MC_DUE_REPORT);
  mc->state         = MC_AWAY;
  mc->todo          = 0;
  mc->asking        = 0;
  mc->again         = false;
  mc->channels_from = 0;
  mc->nodes_from    = 0;
  mc->relist        = false;
  mc->learnt        = false;
  mc->orders        = 0;
  mc->running       = false;
  mc->ntasks        = 0;
  mc->tasking       = false;
  mc->renewing      = false;
  mc->nreports      = 0;
  mc->reporting     = false;
  mc->nheard        = 0;
  memset(mc->received, 0, sizeof(mc->received));
  mc_forget(mc);
}

/****************************************************************************
 * Name: mc_over
 *
 * Description:
 *   A session with the layer that cannot go on: its connection closed, so
 *   that no answer of it comes any more, and another made after a while.
 *
 ****************************************************************************/

static void mc_over(FAR struct mc_s *mc, FAR const char *why)
{
  uint32_t wait_s = mc_wait(mc, &mc->wait);

  pnut_log(&mc->module, PNUT_LOG_WARNING,
           "%s: begun again with the layer in %lu s", why,
           (unsigned long)wait_s);
  mc->connecting = false;
  pnut_mesh_provider_disconnect(&mc->layer);
  mc_lost(mc);
  mc_due(mc, MC_DUE_LINK, wait_s);
}

/****************************************************************************
 * Name: mc_ended
 *
 * Description:
 *   Whether an answer of the layer's says that nothing more is to be had on
 *   this connection: it is no provider's (any more), or it takes no calls.
 *   The session is over then, and nothing of it is touched after this.
 *
 ****************************************************************************/

static bool mc_ended(FAR struct mc_s *mc, int status,
                     FAR const pnut_error_t *err)
{
  uint32_t code = err != NULL ? err->code : 0;

  if (code == PNUT_MESH_PROVIDER_ERROR_CODE_NOT_ATTACHED)
    {
      mc_over(mc, "Not attached any more");
      return true;
    }

  if (mc_choked(status, code))
    {
      mc_over(mc, "The layer leaves its calls without an answer");
      return true;
    }

  return false;
}

/* The texts that the layer has not answered are nobody's any more */

static void mc_received_over(FAR struct mc_s *mc)
{
  int i;

  for (i = 0; i < MC_RECEIVED; i++)
    {
      mc->received[i].over = true;
    }
}

/* An order that cannot be done, reported without more */

static void mc_order_fails(FAR struct mc_s *mc, uint32_t order,
                           uint8_t reason)
{
  pnut_mesh_provider_report_request_t report;

  memset(&report, 0, sizeof(report));
  report.order  = order;
  report.result = MC_RESULT(FAILED);
  report.reason = reason;
  mc_report(mc, &report);
}

/****************************************************************************
 * Name: mc_order, mc_orders_opened, mc_orders_open
 ****************************************************************************/

static void mc_order(FAR struct pnut_mesh_provider_client_s *client,
                     int status, FAR const pnut_mesh_provider_order_t *item,
                     FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  if (status != PNUT_STATUS_OK)
    {
      /* With the connection, or by the layer alone: another provider of
       * this id has attached
       */

      if (pnut_client_connected(client->client))
        {
          mc_over(mc, "The orders ended");
        }

      return;
    }

  /* Taken in: another may come, before this one is done.  The connection may
   * turn out to be lost, and the order with it.
   */

  pnut_mesh_provider_orders_credit(client, mc->stream, 1);
  if (mc->state != MC_ATTACHED)
    {
      return;
    }

  switch (item->which_kind)
    {
      case PNUT_MESH_PROVIDER_ORDER_RUN_TAG:
        if (!mc->running)
          {
            mc->running = true;
            MC_TELL(mc, run);
            mc_radio_go(mc);
          }
        break;

      case PNUT_MESH_PROVIDER_ORDER_STOP_TAG:
        mc->running = false;
        mc_work_drop(mc, false);
        mc_received_over(mc);
        MC_TELL(mc, stop);
        mc_radio_rest(mc);
        break;

      case PNUT_MESH_PROVIDER_ORDER_TEXT_TAG:
        if (mc->ops == NULL || mc->ops->text == NULL)
          {
            mc_order_fails(mc, item->kind.text.order, MC_REASON(RADIO));
          }

        MC_TELL(mc, text, &item->kind.text);
        break;

      case PNUT_MESH_PROVIDER_ORDER_GIVE_UP_TAG:
        MC_TELL(mc, give_up, item->kind.give_up.order);
        break;

      case PNUT_MESH_PROVIDER_ORDER_STORED_TAG:
        MC_TELL(mc, stored, item->kind.stored.key, item->kind.stored.kept);
        break;

      case PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG:
        if (mc->ops == NULL || mc->ops->advertise == NULL)
          {
            mc_order_fails(mc, item->kind.advertise.order, MC_REASON(RADIO));
          }

        MC_TELL(mc, advertise, item->kind.advertise.order,
                item->kind.advertise.neighbours);
        break;

      case PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG:
        mc_task_add(mc, MC_TASK_ADD, item->kind.add_channel.order, "");
        break;

      case PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG:
        mc_task_add(mc, MC_TASK_REMOVE, item->kind.remove_channel.order,
                    item->kind.remove_channel.id);
        break;

      case PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG:
        mc_task_add(mc, MC_TASK_KEYS, item->kind.make_keys.order, "");
        break;

      case PNUT_MESH_PROVIDER_ORDER_NODES_CHANGED_TAG:
        mc_know(mc);
        break;

      default:
        pnut_log(&mc->module, PNUT_LOG_DEBUG, "An order not known: %d",
                 (int)item->which_kind);
        break;
    }
}

static void mc_orders_opened(FAR struct pnut_mesh_provider_client_s *client,
                             int status, FAR const pnut_error_t *err,
                             FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->orders = status == PNUT_STATUS_OK ? 2 : 0;
  if (status == PNUT_STATUS_TIMEOUT)
    {
      /* That stream holds one of the client's calls until its connection
       * ends
       */

      mc_over(mc, "The layer said nothing of its orders");
    }
  else if (mc->orders == 0 && !mc_ended(mc, status, err))
    {
      mc_later(mc);
    }
}

static void mc_orders_open(FAR struct mc_s *mc)
{
  static const pnut_mesh_provider_orders_request_t in;
  int ret;

  if (mc->orders != 0)
    {
      return;
    }

  mc->orders = 1;
  ret = pnut_mesh_provider_orders(&mc->layer, &in, MC_CREDIT,
                                  mc_ms(mc, MC_CALL_S), mc_orders_opened,
                                  mc_order, mc, &mc->stream);
  if (ret < 0)
    {
      mc->orders = 0;
      mc_later(mc);
    }
}

/****************************************************************************
 * Name: mc_learn_failed
 *
 * Description:
 *   One step of the learning had no answer, or a refusal: again after a
 *   while, unless the session is over.
 *
 * Returned Value:
 *   Whether the session goes on.
 *
 ****************************************************************************/

static bool mc_learn_failed(FAR struct mc_s *mc, uint8_t what, int status,
                            FAR const pnut_error_t *err)
{
  uint32_t wait_s;

  /* The connection is lost: the client says so next */

  if (!pnut_client_connected(mc->layer.client) || mc_ended(mc, status, err))
    {
      return false;
    }

  mc->todo |= what;
  wait_s = mc_later(mc);
  pnut_log(&mc->module, PNUT_LOG_WARNING,
           "The layer: status %d, code %lu; again in %lu s", status,
           err != NULL ? (unsigned long)err->code : 0ul,
           (unsigned long)wait_s);
  return true;
}

/****************************************************************************
 * Name: mc_tell_own, mc_own_told
 *
 * Description:
 *   The owner's node, made of the key.  A new one is in use by then, whether
 *   the layer takes it or not: the order for it is done once it was told of,
 *   and the telling goes on until the layer takes it.
 *
 ****************************************************************************/

static void mc_own_told(FAR struct pnut_mesh_provider_client_s *client,
                        int status,
                        FAR const pnut_mesh_provider_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  bool renewed;

  /* A new node's, unless it is still to be told: this was the old one */

  renewed    = mc->renewing && !(mc->todo & MC_TODO_OWN);
  mc->asking = 0;
  if (status != PNUT_STATUS_OK &&
      !mc_learn_failed(mc, MC_TODO_OWN, status, err))
    {
      return;
    }

  if (renewed)
    {
      mc->renewing = false;
      mc_task_end(mc, MC_RESULT(DONE), MC_REASON(NONE), "");
      return;
    }

  mc_go_on(mc);
}

static int mc_tell_own(FAR struct mc_s *mc)
{
  pnut_mesh_provider_own_node_request_t in;

  memset(&in, 0, sizeof(in));
  mc_node_id(mc->pub, in.id);
  snprintf(in.node, sizeof(in.node), "%02X%02X", mc->pub[0], mc->pub[1]);
  strlcpy(in.name, mc->name, sizeof(in.name));
  in.group_max   = MC_TEXT_MAX - MC_NAME_END - strlen(mc->name);
  in.advert_last = mc->advert_last;
  in.advert_mesh = mc->advert_mesh;
  in.text_last   = mc->text_last;
  return pnut_mesh_provider_own_node(&mc->layer, &in, mc_ms(mc, MC_CALL_S),
                                     mc_own_told, mc);
}

/****************************************************************************
 * Name: mc_list
 *
 * Description:
 *   The channels as the layer is told of them, all in one: those there, and
 *   one more; or, for the one at a place, another, or none.
 *
 ****************************************************************************/

static int mc_list(FAR struct mc_s *mc, int at,
                   FAR const struct mc_channel_s *other,
                   pnut_mesh_provider_channels_done_t done)
{
  FAR const struct mc_channel_s *channel;
  int n = mc->nchannels + (at < 0 && other != NULL);
  int i;

  memset(&mc->list, 0, sizeof(mc->list));
  for (i = 0; i < n; i++)
    {
      channel = i == at || i == mc->nchannels ? other : &mc->channels[i];
      if (channel != NULL)
        {
          mc->list.channels[mc->list.channels_count++] = channel->told;
        }
    }

  return pnut_mesh_provider_channels(&mc->layer, &mc->list,
                                     mc_ms(mc, MC_FLASH_S), done, mc);
}

static void mc_listed(FAR struct pnut_mesh_provider_client_s *client,
                      int status, FAR const pnut_mesh_provider_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->asking = 0;
  if (status == PNUT_STATUS_TIMEOUT)
    {
      mc_over(mc, "The layer said nothing of the channels");
      return;
    }

  if (status != PNUT_STATUS_OK)
    {
      if (!pnut_client_connected(client->client) ||
          mc_ended(mc, status, err))
        {
          return;
        }

      /* Its flash failed: the rest goes on without */

      pnut_log(&mc->module, PNUT_LOG_WARNING,
               "The layer did not keep the channels: again in %d s",
               MC_REFUSED_S);
      mc->todo |= MC_TODO_LIST;
      mc_due(mc, MC_DUE_CHANNELS, MC_REFUSED_S);
    }

  mc_go_on(mc);
}

/****************************************************************************
 * Name: mc_channels_read, mc_channels_page, mc_channels_ask
 *
 * Description:
 *   The channels the layer keeps, page after page.  The public one is always
 *   there: where the layer does not have it, it is told, and so it is where
 *   it lists one whose key is gone, which leaves the list.
 *
 ****************************************************************************/

static void mc_channel_read(FAR struct mc_s *mc,
                            FAR const pnut_mesh_provider_known_channel_t *in)
{
  FAR struct mc_channel_s *channel = &mc->channels[mc->nchannels];
  int i;

  if (mc->nchannels == MC_CHANNELS)
    {
      mc->relist = true;
      return;
    }

  mc_channel_public(channel);
  if (strcmp(channel->told.id, in->channel.id) != 0 &&
      mc_channel_kept(channel, in->channel.name, in->key.bytes,
                      in->key.size) < 0)
    {
      pnut_wipe(channel, sizeof(*channel));
      pnut_log(&mc->module, PNUT_LOG_WARNING,
               "A channel without its key: left out");
      mc->relist = true;
      return;
    }

  /* Listed by another id, or twice: the list is not one to keep */

  for (i = 0; i < mc->nchannels &&
       strcmp(mc->channels[i].told.id, channel->told.id) != 0; i++);

  if (strcmp(channel->told.id, in->channel.id) != 0)
    {
      mc->relist = true;
    }

  if (i < mc->nchannels)
    {
      pnut_wipe(channel, sizeof(*channel));
      mc->relist = true;
      return;
    }

  mc->nchannels++;
}

static void mc_channels_read(FAR struct mc_s *mc)
{
  int i;

  for (i = 0; i < mc->nchannels &&
       mc->channels[i].told.kind != PNUT_MESH_CHANNEL_KIND_PUBLIC; i++);

  if (i == mc->nchannels)
    {
      /* First, as it is the first a new phone has.  It is never left out
       * for want of room.
       */

      if (mc->nchannels == MC_CHANNELS)
        {
          mc->nchannels--;
          pnut_log(&mc->module, PNUT_LOG_WARNING,
                   "Too many channels: the last left out");
        }

      memmove(&mc->channels[1], &mc->channels[0],
              mc->nchannels * sizeof(mc->channels[0]));
      mc_channel_public(&mc->channels[0]);
      mc->nchannels++;
      mc->relist = true;
    }

  if (mc->relist)
    {
      mc->relist = false;
      mc->todo  |= MC_TODO_LIST;
    }
}

static void mc_channels_page(FAR struct pnut_mesh_provider_client_s *client,
                             int status,
                             FAR const pnut_mesh_provider_known_channels_t
                               *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  pb_size_t i;

  mc->asking = 0;
  if (status != PNUT_STATUS_OK)
    {
      mc->channels_from = 0;
      mc_learn_failed(mc, MC_TODO_CHANNELS, status, err);
      return;
    }

  for (i = 0; i < out->channels_count; i++)
    {
      mc_channel_read(mc, &out->channels[i]);
    }

  if (out->next > mc->channels_from)
    {
      mc->channels_from = out->next;
      mc->todo         |= MC_TODO_CHANNELS;
    }
  else
    {
      mc->channels_from = 0;
      mc_channels_read(mc);
    }

  mc_go_on(mc);
}

static int mc_channels_ask(FAR struct mc_s *mc)
{
  pnut_mesh_provider_known_request_t in;

  if (mc->channels_from == 0)
    {
      pnut_wipe(mc->channels, sizeof(mc->channels));
      mc->nchannels = 0;
      mc->relist    = false;
    }

  memset(&in, 0, sizeof(in));
  in.from = mc->channels_from;
  return pnut_mesh_provider_known_channels(&mc->layer, &in,
                                           mc_ms(mc, MC_CALL_S),
                                           mc_channels_page, mc);
}

/****************************************************************************
 * Name: mc_nodes_page, mc_nodes_ask
 *
 * Description:
 *   The nodes the layer keeps, page after page, then those let go that it
 *   does not.  When they changed meanwhile, or a page did not come, from the
 *   first page and another mark.
 *
 ****************************************************************************/

static void mc_nodes_page(FAR struct pnut_mesh_provider_client_s *client,
                          int status,
                          FAR const pnut_mesh_provider_known_nodes_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  uint8_t key[PNUT_ED25519_PUBLIC];
  int gone;
  pb_size_t i;

  mc->asking = 0;
  if (status != PNUT_STATUS_OK)
    {
      mc->nodes_from = 0;
      mc_learn_failed(mc, MC_TODO_NODES, status, err);
      return;
    }

  if (mc->again)
    {
      mc->again = false;
      mc->nodes_from  = 0;
      mc->todo |= MC_TODO_NODES;
      mc_go_on(mc);
      return;
    }

  for (i = 0; i < out->nodes_count; i++)
    {
      if (mc_node_key(out->nodes[i].id, key))
        {
          mc_peers_name(&mc->peers, key, out->nodes[i].announced,
                        out->nodes[i].kept);
        }
    }

  if (out->next > mc->nodes_from)
    {
      mc->nodes_from = out->next;
      mc->todo      |= MC_TODO_NODES;
    }
  else
    {
      mc->nodes_from = 0;
      gone = mc_peers_sweep(&mc->peers);
      pnut_log(&mc->module, PNUT_LOG_DEBUG,
               "The layer's nodes read, %d let go", gone);
    }

  mc_go_on(mc);
}

static int mc_nodes_ask(FAR struct mc_s *mc)
{
  pnut_mesh_provider_known_request_t in;

  if (mc->nodes_from == 0)
    {
      mc->again = false;
      mc_peers_mark(&mc->peers);
    }

  memset(&in, 0, sizeof(in));
  in.from = mc->nodes_from;
  return pnut_mesh_provider_known_nodes(&mc->layer, &in,
                                        mc_ms(mc, MC_CALL_S),
                                        mc_nodes_page, mc);
}

/****************************************************************************
 * Name: mc_learn
 *
 * Description:
 *   The next thing to learn or tell, one call at a time.
 *
 * Returned Value:
 *   Whether one is under way, or waits for its time.
 *
 ****************************************************************************/

static bool mc_learn(FAR struct mc_s *mc)
{
  uint8_t what = 0;
  int ret;

  if (mc->asking != 0 || mc->due[MC_DUE_LINK] != 0)
    {
      return true;
    }

  if (mc->todo & MC_TODO_OWN)
    {
      what = MC_TODO_OWN;
      ret  = mc_tell_own(mc);
    }
  else if (mc->todo & MC_TODO_CHANNELS)
    {
      what = MC_TODO_CHANNELS;
      ret  = mc_channels_ask(mc);
    }
  else if ((mc->todo & MC_TODO_LIST) && mc->due[MC_DUE_CHANNELS] == 0 &&
           !mc->tasking)
    {
      what = MC_TODO_LIST;
      ret  = mc_list(mc, -1, NULL, mc_listed);
    }
  else if (mc->todo & MC_TODO_NODES)
    {
      what = MC_TODO_NODES;
      ret  = mc_nodes_ask(mc);
    }
  else
    {
      return false;
    }

  if (ret < 0)
    {
      mc_later(mc);
      return true;
    }

  mc->asking = what;
  mc->todo  &= ~what;
  return true;
}

/****************************************************************************
 * Name: mc_go_on
 *
 * Description:
 *   What comes next, attached: learn what there is to learn, then take the
 *   orders.
 *
 ****************************************************************************/

static void mc_go_on(FAR struct mc_s *mc)
{
  if (mc->state != MC_ATTACHED)
    {
      return;
    }

  if (mc->identity)
    {
      if (mc_learn(mc))
        {
          return;
        }

      if (!mc->learnt)
        {
          mc->learnt = true;
          pnut_log(&mc->module, PNUT_LOG_INFO,
                   "Attached, with %d channels", mc->nchannels);
        }

      mc_task_next(mc);
      mc_radio_go(mc);
    }

  mc_orders_open(mc);
}

/****************************************************************************
 * Name: mc_known
 *
 * Description:
 *   The owner's identity in use, one of the layer's or a new one.
 *
 ****************************************************************************/

static void mc_known(FAR struct mc_s *mc, FAR const uint8_t *secret,
                     FAR const uint8_t *pub)
{
  size_t len = mc_utf8_prefix(mc->own_name, MC_TEXT_NAME);

  mc->identity = true;
  memcpy(mc->secret, secret, sizeof(mc->secret));
  memcpy(mc->pub, pub, sizeof(mc->pub));
  memset(mc->name, 0, sizeof(mc->name));
  memcpy(mc->name, mc->own_name, len);
  if (len == 0)
    {
      mc_advert_key_name(mc->pub, mc->name);
    }
}

/****************************************************************************
 * Name: mc_reports, mc_reported
 *
 * Description:
 *   The first report that waits, once the one before is answered.  One that
 *   got no answer is told again: the layer takes it twice.
 *
 ****************************************************************************/

static void mc_reported(FAR struct pnut_mesh_provider_client_s *client,
                        int status,
                        FAR const pnut_mesh_provider_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->reporting = false;
  if (status != PNUT_STATUS_OK &&
      (!pnut_client_connected(client->client) || mc_ended(mc, status, err)))
    {
      return;
    }

  if (status == PNUT_STATUS_TIMEOUT || status == PNUT_STATUS_BUSY)
    {
      mc_due(mc, MC_DUE_REPORT, MC_WAIT_S);
      return;
    }

  mc->nreports--;
  memmove(&mc->reports[0], &mc->reports[1],
          mc->nreports * sizeof(mc->reports[0]));
  mc_reports(mc);
}

static void mc_reports(FAR struct mc_s *mc)
{
  if (mc->reporting || mc->nreports == 0 || mc->due[MC_DUE_REPORT] != 0)
    {
      return;
    }

  mc->reporting = true;
  if (pnut_mesh_provider_report(&mc->layer, &mc->reports[0],
                                mc_ms(mc, MC_CALL_S), mc_reported, mc) < 0)
    {
      mc->reporting = false;
      mc_due(mc, MC_DUE_REPORT, MC_WAIT_S);
    }
}

/****************************************************************************
 * Name: mc_task_end, mc_task_failed
 *
 * Description:
 *   The task under way is over, and reported; the next begins.
 *
 *   mc_task_failed() is for the answer to a call of it: whether it is not
 *   OK, and all is done about that.  Without an answer nobody knows what the
 *   layer kept: it is asked for everything again, in another session.
 *
 ****************************************************************************/

static void mc_task_end(FAR struct mc_s *mc, uint8_t result, uint8_t reason,
                        FAR const char *channel)
{
  pnut_mesh_provider_report_request_t report;

  if (!mc->tasking)
    {
      return;                     /* The layer went meanwhile */
    }

  memset(&report, 0, sizeof(report));
  report.order  = mc->tasks[0].order;
  report.result = result;
  report.reason = reason;
  strlcpy(report.channel, channel, sizeof(report.channel));

  pnut_wipe(&mc->added, sizeof(mc->added));
  pnut_wipe(mc->made, sizeof(mc->made));
  pnut_wipe(mc->made_pub, sizeof(mc->made_pub));
  mc->tasking = false;
  mc->ntasks--;
  memmove(&mc->tasks[0], &mc->tasks[1], mc->ntasks * sizeof(mc->tasks[0]));

  /* From here on the layer may turn out to be gone, in any call */

  mc_report(mc, &report);
  mc_go_on(mc);
  mc_task_next(mc);
}

static void mc_task_fails(FAR struct mc_s *mc, uint8_t reason)
{
  mc_task_end(mc, MC_RESULT(FAILED), reason, "");
}

static bool mc_task_failed(FAR struct mc_s *mc, int status,
                           FAR const pnut_error_t *err)
{
  if (status == PNUT_STATUS_OK)
    {
      return false;
    }

  if (!pnut_client_connected(mc->layer.client) || mc_ended(mc, status, err))
    {
      return true;
    }

  if (status == PNUT_STATUS_TIMEOUT)
    {
      mc_over(mc, "The layer said nothing of a key or a channel");
      return true;
    }

  mc_task_fails(mc, MC_REASON(KEPT_NOT));
  return true;
}

/* A call of the task's that could not be made */

static void mc_task_called(FAR struct mc_s *mc, int ret)
{
  if (ret < 0)
    {
      mc_task_fails(mc, MC_REASON(KEPT_NOT));
    }
}

/* A key to the layer, answered once it is on flash */

static void mc_keep(FAR struct mc_s *mc, FAR const char *channel,
                    FAR const uint8_t *key, size_t len,
                    pnut_mesh_provider_keys_done_t done)
{
  pnut_mesh_provider_keys_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  in.order    = mc->tasks[0].order;
  in.key.size = len;
  strlcpy(in.channel, channel, sizeof(in.channel));
  memcpy(in.key.bytes, key, len);
  ret = pnut_mesh_provider_keys(&mc->layer, &in, mc_ms(mc, MC_FLASH_S), done,
                                mc);
  pnut_wipe(&in, sizeof(in));
  mc_task_called(mc, ret);
}

/****************************************************************************
 * Name: mc_make_run, mc_make_done, mc_made_kept
 *
 * Description:
 *   A new identity: made on the worker, kept by the layer, then used.
 *   MeshCore keeps the public keys that begin with 00 or FF for itself, so
 *   another is made then.  What was ordered before the layer's answer is
 *   over, and the nodes' secrets and ways are of the old one.
 *
 ****************************************************************************/

static void mc_make_run(FAR void *body)
{
  FAR struct mc_make_s *work = body;
  uint8_t seed[PNUT_ED25519_SEED];
  int i;

  for (i = 0; i < MC_MAKE_TRIES; i++)
    {
      work->ret = work->random(seed, sizeof(seed));
      if (work->ret >= 0)
        {
          work->ret = pnut_ed25519_keypair(seed, work->pub, work->secret);
        }

      if (work->ret < 0 || (work->pub[0] != 0x00 && work->pub[0] != 0xff))
        {
          break;
        }

      work->ret = -EIO;           /* So many of them are not random */
    }

  pnut_wipe(seed, sizeof(seed));
}

static void mc_made_kept(FAR struct pnut_mesh_provider_client_s *client,
                         int status,
                         FAR const pnut_mesh_provider_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  if (mc_task_failed(mc, status, err))
    {
      return;
    }

  pnut_log(&mc->module, PNUT_LOG_INFO, "The owner's node is a new one");
  mc_work_drop(mc, false);
  mc_known(mc, mc->made, mc->made_pub);
  mc_peers_renew(&mc->peers);
  mc->renewing = true;
  mc->todo    |= MC_TODO_OWN;
  if (!mc->learnt)
    {
      mc->todo |= MC_TODO_CHANNELS | MC_TODO_NODES;
    }

  mc_received_over(mc);
  MC_TELL(mc, renewed);
  mc_go_on(mc);
}

static void mc_make_done(FAR struct mc_s *mc, FAR void *body)
{
  FAR struct mc_make_s *work = body;

  if (work->ret < 0)
    {
      pnut_log(&mc->module, PNUT_LOG_ERROR, "No key made: %d", work->ret);
      mc_task_fails(mc, MC_REASON(NO_RANDOM));
      return;
    }

  memcpy(mc->made, work->secret, sizeof(mc->made));
  memcpy(mc->made_pub, work->pub, sizeof(mc->made_pub));
  mc_keep(mc, "", mc->made, sizeof(mc->made), mc_made_kept);
}

/****************************************************************************
 * Name: mc_channel_at
 *
 * Description:
 *   A channel's place here by its id, or -1.
 *
 ****************************************************************************/

static int mc_channel_at(FAR struct mc_s *mc, FAR const char *id)
{
  int i;

  for (i = 0; i < mc->nchannels; i++)
    {
      if (strcmp(mc->channels[i].told.id, id) == 0)
        {
          return i;
        }
    }

  return -1;
}

/****************************************************************************
 * Name: mc_given, mc_key_kept, mc_added_listed
 *
 * Description:
 *   A channel added: what the owner gave read, its key kept by the layer,
 *   then the list with it; only then is it one of ours.
 *
 *   One joined already stays as it is.  But where its name was lost, it
 *   takes the one given now: the layer has its key, and is told the list.
 *
 ****************************************************************************/

static void mc_added_listed(FAR struct pnut_mesh_provider_client_s *client,
                            int status,
                            FAR const pnut_mesh_provider_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  FAR struct mc_channel_s *channel;
  int at;

  if (mc_task_failed(mc, status, err))
    {
      return;
    }

  at       = mc_channel_at(mc, mc->added.told.id);
  channel  = &mc->channels[at >= 0 ? at : mc->nchannels++];
  *channel = mc->added;
  mc->todo &= ~MC_TODO_LIST;
  mc_task_end(mc, MC_RESULT(DONE), MC_REASON(NONE), channel->told.id);
}

static void mc_key_kept(FAR struct pnut_mesh_provider_client_s *client,
                        int status,
                        FAR const pnut_mesh_provider_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  if (!mc_task_failed(mc, status, err))
    {
      mc_task_called(mc, mc_list(mc, -1, &mc->added, mc_added_listed));
    }
}

static void mc_given(FAR struct pnut_mesh_provider_client_s *client,
                     int status,
                     FAR const pnut_mesh_provider_known_channels_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  int at;

  if (mc_task_failed(mc, status, err))
    {
      return;
    }

  if (out->channels_count == 0 ||
      mc_channel_given(&mc->added, out->channels[0].channel.name,
                       out->channels[0].typed, out->channels[0].link) < 0)
    {
      mc_task_fails(mc, MC_REASON(BAD_CHANNEL));
      return;
    }

  at = mc_channel_at(mc, mc->added.told.id);
  if (at >= 0 && mc->channels[at].told.name[0] == '\0')
    {
      mc_task_called(mc, mc_list(mc, at, &mc->added, mc_added_listed));
    }
  else if (at >= 0)
    {
      mc_task_end(mc, MC_RESULT(DONE), MC_REASON(NONE), mc->added.told.id);
    }
  else if (mc->nchannels == MC_CHANNELS)
    {
      mc_task_fails(mc, MC_REASON(FULL));
    }
  else
    {
      mc_keep(mc, mc->added.told.id, mc->added.secret, MC_CHANNEL_KEY,
              mc_key_kept);
    }
}

/****************************************************************************
 * Name: mc_left_listed
 *
 * Description:
 *   A channel left: the layer has the list without it.
 *
 ****************************************************************************/

static void mc_left_listed(FAR struct pnut_mesh_provider_client_s *client,
                           int status,
                           FAR const pnut_mesh_provider_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  int at;

  if (mc_task_failed(mc, status, err))
    {
      return;
    }

  at = mc_channel_at(mc, mc->tasks[0].channel);
  if (at >= 0)
    {
      mc->nchannels--;
      memmove(&mc->channels[at], &mc->channels[at + 1],
              (mc->nchannels - at) * sizeof(mc->channels[0]));
      pnut_wipe(&mc->channels[mc->nchannels], sizeof(mc->channels[0]));
    }

  mc->todo &= ~MC_TODO_LIST;
  mc_task_end(mc, MC_RESULT(DONE), MC_REASON(NONE), "");
}

/****************************************************************************
 * Name: mc_task_next, mc_task_add
 *
 * Description:
 *   The orders that change the keys or the channels, one after another: each
 *   tells the whole list.  Those for a channel wait until the channels are
 *   read; without an identity, whose learning brings them, there are none.
 *
 ****************************************************************************/

static void mc_task_next(FAR struct mc_s *mc)
{
  FAR struct mc_task_s *task = &mc->tasks[0];
  pnut_mesh_provider_known_request_t in;
  struct mc_make_s work;
  int at;

  if (mc->tasking || mc->ntasks == 0 ||
      (task->kind != MC_TASK_KEYS && mc->identity && !mc->learnt))
    {
      return;
    }

  mc->tasking = true;
  if (task->kind == MC_TASK_KEYS)
    {
      memset(&work, 0, sizeof(work));
      work.random = mc->config.random;
      mc_task_called(mc, mc_work_add(mc, 0, true, mc_make_run,
                                     mc_make_done, &work, sizeof(work)));
    }
  else if (!mc->identity)
    {
      mc_task_fails(mc, MC_REASON(KEPT_NOT));
    }
  else if (task->kind == MC_TASK_ADD)
    {
      memset(&in, 0, sizeof(in));
      in.order = task->order;
      mc_task_called(mc,
                     pnut_mesh_provider_known_channels(&mc->layer, &in,
                                                       mc_ms(mc, MC_CALL_S),
                                                       mc_given, mc));
    }
  else
    {
      at = mc_channel_at(mc, task->channel);
      if (at >= 0 &&
          mc->channels[at].told.kind == PNUT_MESH_CHANNEL_KIND_PUBLIC)
        {
          mc_task_fails(mc, MC_REASON(BUILT_IN));
        }
      else
        {
          mc_task_called(mc, mc_list(mc, at, NULL, mc_left_listed));
        }
    }
}

static void mc_task_add(FAR struct mc_s *mc, uint8_t kind, uint32_t order,
                        FAR const char *channel)
{
  FAR struct mc_task_s *task;

  if (mc->ntasks == MC_TASKS)
    {
      /* The layer orders one of a kind at a time */

      mc_order_fails(mc, order, MC_REASON(KEPT_NOT));
      return;
    }

  task        = &mc->tasks[mc->ntasks++];
  task->kind  = kind;
  task->order = order;
  strlcpy(task->channel, channel, sizeof(task->channel));
  mc_task_next(mc);
}

/****************************************************************************
 * Name: mc_public_run, mc_public_done
 *
 * Description:
 *   The key that Start had: its public one made, which checks it too.  One
 *   that is none is as no identity, but the layer has it all the same, and a
 *   new one replaces it.
 *
 ****************************************************************************/

static void mc_public_run(FAR void *body)
{
  FAR struct mc_public_s *work = body;

  work->ret = pnut_ed25519_public(work->secret, work->pub);
}

static void mc_public_done(FAR struct mc_s *mc, FAR void *body)
{
  FAR struct mc_public_s *work = body;

  mc->state = MC_ATTACHED;
  if (work->ret < 0)
    {
      pnut_log(&mc->module, PNUT_LOG_ERROR,
               "The owner's key is none: %d", work->ret);
    }
  else
    {
      mc_known(mc, work->secret, work->pub);
      mc->todo = MC_TODO_OWN | MC_TODO_CHANNELS | MC_TODO_NODES;
    }

  mc_go_on(mc);
}

/****************************************************************************
 * Name: mc_attached, mc_attach
 ****************************************************************************/

/* A time that Start has.  The layer may have gone before it took a later
 * one, which was used all the same.
 */

static void mc_time_kept(FAR int64_t *kept, int64_t given)
{
  if (given > *kept)
    {
      *kept = given;
    }
}

static void mc_attached(FAR struct pnut_mesh_provider_client_s *client,
                        int status,
                        FAR const pnut_mesh_provider_start_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  struct mc_public_s work;
  uint32_t code = err != NULL ? err->code : 0;
  int ret;

  if (status != PNUT_STATUS_OK)
    {
      if (!pnut_client_connected(client->client))
        {
          return;
        }

      if (code == PNUT_MESH_PROVIDER_ERROR_CODE_PERMISSION ||
          code == PNUT_MESH_PROVIDER_ERROR_CODE_BAD_ID ||
          code == PNUT_MESH_PROVIDER_ERROR_CODE_BAD_DESCRIPTION)
        {
          if (!mc->refused)
            {
              mc->refused = true;
              pnut_log(&mc->module, PNUT_LOG_ERROR,
                       "Refused by the layer: %s", err->text);
            }

          mc_due(mc, MC_DUE_LINK, MC_REFUSED_S);
        }
      else if (code == PNUT_MESH_PROVIDER_ERROR_CODE_NOT_YET)
        {
          mc_due(mc, MC_DUE_LINK, mc_asked(err));
        }
      else if (!mc_ended(mc, status, err))
        {
          mc_later(mc);
        }

      return;
    }

  mc->refused = false;
  mc_time_kept(&mc->advert_last, out->advert_last);
  mc_time_kept(&mc->advert_mesh, out->advert_mesh);
  mc_time_kept(&mc->text_last, out->text_last);
  strlcpy(mc->own_name, out->name, sizeof(mc->own_name));

  if (out->identity.size == 0)
    {
      mc->state = MC_ATTACHED;
      pnut_log(&mc->module, PNUT_LOG_INFO, "Attached, without an identity");
      mc_go_on(mc);
      return;
    }

  memset(&work, 0, sizeof(work));
  mc->state = MC_CHECKING;
  if (out->identity.size == sizeof(work.secret))
    {
      memcpy(work.secret, out->identity.bytes, sizeof(work.secret));
    }

  ret = mc_work_add(mc, 0, true, mc_public_run, mc_public_done, &work,
                    sizeof(work));
  pnut_wipe(&work, sizeof(work));
  if (ret < 0)
    {
      mc_over(mc, "The owner's key not looked at");
    }
}

static void mc_attach(FAR struct mc_s *mc)
{
  pnut_mesh_provider_attach_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.id, mc->module.name, sizeof(in.id));
  strlcpy(in.network, MC_NETWORK, sizeof(in.network));
  strlcpy(in.tag, MC_TAG, sizeof(in.tag));
  in.has_direct     = true;
  in.direct.max     = MC_TEXT_MAX;
  in.direct.receipt = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;

  /* With a name made of a key, so that the layer need not tell Messages
   * another number once it knows the name
   */

  in.has_group      = true;
  in.group.max      = MC_TEXT_MAX - MC_NAME_END - MC_NAME_MADE;
  in.group.receipt  = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_NONE;
  in.channels       = MC_CHANNELS;
  in.texts          = MC_QUEUE_TEXTS;
  if (pnut_mesh_provider_attach(&mc->layer, &in, mc_ms(mc, MC_CALL_S),
                                mc_attached, mc) < 0)
    {
      mc_later(mc);
    }
}

/****************************************************************************
 * Name: mc_layer_state, mc_link
 *
 * Description:
 *   The connection to the layer came up, or is lost.  mc_link() is what
 *   waited: to connect, to attach, or to go on.
 *
 ****************************************************************************/

static void mc_layer_state(FAR struct pnut_mesh_provider_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  if (!connected)
    {
      pnut_log(&mc->module, PNUT_LOG_INFO, "The layer is gone");
      mc_lost(mc);
      return;
    }

  mc->state = MC_ATTACHING;
  mc_attach(mc);
}

static void mc_link(FAR struct mc_s *mc)
{
  int ret;

  if (!mc->connecting)
    {
      ret = pnut_mesh_provider_connect(mc->module.loop, MC_LAYER,
                                       mc_layer_state, mc, &mc->layer);
      if (ret < 0)
        {
          pnut_log(&mc->module, PNUT_LOG_ERROR,
                   "No client of the layer: %d", ret);
          mc_due(mc, MC_DUE_LINK, MC_REFUSED_S);
          return;
        }

      mc->connecting = true;
    }
  else if (mc->state == MC_ATTACHING)
    {
      mc_attach(mc);
    }
  else
    {
      mc_go_on(mc);
    }
}

/****************************************************************************
 * Name: mc_sent, mc_heard_told, mc_received_told
 *
 * Description:
 *   Radio's answer to a packet, and the layer's to a node and to a text.
 *
 ****************************************************************************/

static void mc_sent(FAR struct pnut_radio_client_s *client, int status,
                    FAR const pnut_radio_send_reply_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;
  struct mc_tuned_s setup;
  uint32_t code = err != NULL ? err->code : PNUT_RADIO_ERROR_CODE_NONE;

  mc->sending = false;

  /* No other packet before the radio is set up as it is to be */

  if (mc->radio_state == MC_RADIO_ON && mc_choked(status, code))
    {
      mc_radio_silent(mc);
    }
  else if (!mc_radio_not_open(mc, code) && mc->radio_state == MC_RADIO_ON &&
           mc->due[MC_DUE_TUNE] == 0 && mc_untuned(mc, &setup))
    {
      mc_radio_tell(mc, false);
    }

  if (status == PNUT_STATUS_OK)
    {
      MC_TELL(mc, answer, PNUT_RADIO_ERROR_CODE_NONE, out->air_us, 0);
    }
  else if (code != PNUT_RADIO_ERROR_CODE_NONE)
    {
      MC_TELL(mc, answer, code, 0, err->wait_s);
    }
  else
    {
      MC_TELL(mc, answer, MC_QUEUE_NO_ANSWER, 0, 0);
    }

  mc_tune(mc);
}

static void mc_heard_told(FAR struct pnut_mesh_provider_client_s *client,
                          int status,
                          FAR const pnut_mesh_provider_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_s *mc = arg;

  mc->nheard--;
  if (status != PNUT_STATUS_OK && !mc_ended(mc, status, err))
    {
      pnut_log(&mc->module, PNUT_LOG_DEBUG,
               "The layer did not take a node: status %d", status);
    }
}

static void mc_received_told(FAR struct pnut_mesh_provider_client_s *client,
                             int status,
                             FAR const pnut_mesh_provider_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mc_received_s *received = arg;
  FAR struct mc_s *mc = received->mc;

  received->used = false;
  if (pnut_client_connected(client->client) && !mc_ended(mc, status, err) &&
      !received->over)
    {
      MC_TELL(mc, received, received->number, status == PNUT_STATUS_OK);
    }
}

/****************************************************************************
 * Name: mc_close
 ****************************************************************************/

static void mc_close(FAR struct mc_s *mc)
{
  if (mc->connecting)
    {
      mc->connecting = false;
      pnut_mesh_provider_disconnect(&mc->layer);
    }

  mc_lost(mc);
  if (mc->settings_open)
    {
      pnut_meshcore_settings_close(&mc->settings);
      mc->settings_open = false;
    }

  if (mc->radio_reading)
    {
      pnut_radio_info_unsubscribe(&mc->radio_topic);
      mc->radio_reading = false;
    }

  if (mc->time_reading)
    {
      pnut_time_change_unsubscribe(&mc->time_topic);
      mc->time_reading = false;
    }

  if (mc->timer != NULL)
    {
      pnut_timer_cancel(mc->module.loop, mc->timer);
      mc->timer = NULL;
    }

  if (mc->traffic != NULL)
    {
      mc_traffic_free(mc->traffic);
      mc->traffic = NULL;
      mc->ops     = NULL;
    }

  free(mc->table);
  mc->table = NULL;
}

/****************************************************************************
 * Name: mc_start
 ****************************************************************************/

static int mc_start(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct mc_s *mc = (FAR struct mc_s *)module;
  int ret;

  mc->table = calloc(mc->config.nodes, sizeof(*mc->table));
  if (mc->table == NULL)
    {
      return -ENOMEM;
    }

  mc_peers_init(&mc->peers, mc->table, mc->config.nodes);
  if (mc->ops == NULL)
    {
      mc->traffic = mc_traffic_new(mc);
      if (mc->traffic == NULL)
        {
          mc_close(mc);
          return -ENOMEM;
        }

      mc->ops        = &g_mc_traffic;
      mc->config.arg = mc->traffic;
    }

  ret = pnut_meshcore_settings_open(module, mc_settings_said, mc,
                                    &mc->settings);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "No settings: %d", ret);
      mc_close(mc);
      return ret;
    }

  mc->settings_open = true;

  /* Without them it still hears, and sends texts */

  ret = pnut_radio_info_subscribe(loop, mc_radio_said, mc,
                                  &mc->radio_topic);
  mc->radio_reading = ret >= 0;
  if (ret >= 0)
    {
      ret = pnut_time_change_subscribe(loop, mc_time_said, mc,
                                       &mc->time_topic);
      mc->time_reading = ret >= 0;
    }

  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "A topic is not read: %d", ret);
    }

  mc_link(mc);
  pnut_module_ready(module);
  return OK;
}

/****************************************************************************
 * Name: mc_stop
 ****************************************************************************/

static void mc_stop(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  mc_close((FAR struct mc_s *)module);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_init, mc_deinit
 ****************************************************************************/

void mc_init(FAR struct mc_s *mc, FAR const struct mc_config_s *config)
{
  memset(mc, 0, sizeof(*mc));
  mc->config       = *config;
  mc->ops          = config->ops;
  mc->module.name  = PNUT_NODE_MESHCORE;
  mc->module.start = mc_start;
  mc->module.stop  = mc_stop;
  if (mc->config.second == 0)
    {
      mc->config.second = 1000;
    }

  if (mc->config.random == NULL)
    {
      mc->config.random = pnut_random;
    }
}

void mc_deinit(FAR struct mc_s *mc)
{
  pnut_wipe(&mc->work, sizeof(mc->work));
}

/****************************************************************************
 * Name: mc_now, mc_wall
 ****************************************************************************/

uint64_t mc_now(FAR const struct mc_s *mc)
{
  struct timespec ts;

  if (mc->config.now != NULL)
    {
      return mc->config.now();
    }

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

int64_t mc_wall(FAR const struct mc_s *mc)
{
  return mc->config.wall != NULL ? mc->config.wall() : (int64_t)time(NULL);
}

/****************************************************************************
 * Name: mc_node_key, mc_node_id
 ****************************************************************************/

bool mc_node_key(FAR const char *id, FAR uint8_t *key)
{
  char digits[PNUT_NODE_ID_MAX];
  int i;

  if (pnut_node_id(PNUT_NODE_MESHCORE, id, digits, sizeof(digits)) < 0)
    {
      return false;
    }

  memset(key, 0, PNUT_ED25519_PUBLIC);
  for (i = 0; digits[i] != '\0'; i++)
    {
      key[i / 2] = key[i / 2] << 4 |
                   (digits[i] <= '9' ? digits[i] - '0' :
                                       digits[i] - 'a' + 10);
    }

  return true;
}

void mc_node_id(FAR const uint8_t *key, FAR char *id)
{
  int i;

  for (i = 0; i < PNUT_ED25519_PUBLIC; i++)
    {
      snprintf(id + 2 * i, PNUT_NODE_ID_MAX - 2 * i, "%02x", key[i]);
    }
}

/****************************************************************************
 * Name: mc_report
 ****************************************************************************/

int mc_report(FAR struct mc_s *mc,
              FAR const pnut_mesh_provider_report_request_t *in)
{
  if (mc->state != MC_ATTACHED)
    {
      return -ENOTCONN;
    }

  if (mc->nreports == MC_REPORTS)
    {
      pnut_log(&mc->module, PNUT_LOG_WARNING,
               "The layer takes no reports: one lost");
      return -ENOSPC;
    }

  mc->reports[mc->nreports++] = *in;
  mc_reports(mc);
  return OK;
}

/****************************************************************************
 * Name: mc_own_node, mc_know
 ****************************************************************************/

void mc_own_node(FAR struct mc_s *mc)
{
  if (mc->identity)
    {
      mc->todo |= MC_TODO_OWN;
      mc_go_on(mc);
    }
}

void mc_know(FAR struct mc_s *mc)
{
  /* Without an identity nothing is learnt yet; all of it will be */

  if (!mc->identity)
    {
      return;
    }

  if (mc->asking == MC_TODO_NODES)
    {
      mc->again = true;
      return;
    }

  mc->nodes_from = 0;
  mc->todo      |= MC_TODO_NODES;
  mc_go_on(mc);
}

/****************************************************************************
 * Name: mc_send
 ****************************************************************************/

int mc_send(FAR struct mc_s *mc, FAR const uint8_t *data, size_t len,
            bool spare)
{
  pnut_radio_send_request_t in;
  int ret;

  if (len == 0 || len > sizeof(in.data.bytes))
    {
      return -EINVAL;
    }

  if (!mc->radio_told || mc->sending)
    {
      return -EAGAIN;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.radio, MC_RADIO_NAME, sizeof(in.radio));
  in.data.size = len;
  in.spare     = spare;
  memcpy(in.data.bytes, data, len);
  ret = pnut_radio_send(&mc->radio, &in, mc_ms(mc, MC_SEND_S), mc_sent, mc);
  mc->sending = ret >= 0;
  return ret < 0 ? ret : OK;
}

/****************************************************************************
 * Name: mc_heard, mc_received
 *
 * Description:
 *   With the orders, a call of the learning, one of a task and a report, the
 *   layer's client has as many calls under way as it may have.
 *
 ****************************************************************************/

int mc_heard(FAR struct mc_s *mc,
             FAR const pnut_mesh_provider_heard_request_t *in)
{
  int ret;

  if (mc->state != MC_ATTACHED)
    {
      return -ENOTCONN;
    }

  if (mc->nheard == MC_HEARD)
    {
      return -EBUSY;
    }

  ret = pnut_mesh_provider_heard(&mc->layer, in, mc_ms(mc, MC_CALL_S),
                                 mc_heard_told, mc);
  if (ret < 0)
    {
      return ret;
    }

  mc->nheard++;
  return OK;
}

int mc_received(FAR struct mc_s *mc,
                FAR const pnut_mesh_provider_received_request_t *in,
                uint32_t number)
{
  FAR struct mc_received_s *received = &mc->received[0];
  int ret;

  if (mc->state != MC_ATTACHED)
    {
      return -ENOTCONN;
    }

  while (received->used)
    {
      if (++received == &mc->received[MC_RECEIVED])
        {
          return -EBUSY;
        }
    }

  received->mc     = mc;
  received->over   = false;
  received->number = number;
  ret = pnut_mesh_provider_received(&mc->layer, in, mc_ms(mc, MC_CALL_S),
                                    mc_received_told, received);
  received->used   = ret >= 0;
  return ret < 0 ? ret : OK;
}

/****************************************************************************
 * Name: mc_work
 ****************************************************************************/

int mc_work(FAR struct mc_s *mc, bool first, mc_work_run_t run,
            mc_work_done_t done, FAR const void *body, size_t len)
{
  return mc_work_add(mc, first ? 0 : 1, false, run, done, body, len);
}
