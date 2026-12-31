/****************************************************************************
 * pnut-os/src/meshcore/mc.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider's life (RFC 0039): its program's module.  It
 * attaches to the mesh layer, learns the owner's keys, channels and nodes
 * from it, takes its orders, and has the radio open while it is ordered to
 * run.  What is heard and what is sent is another file's work: it is called
 * through struct mc_ops_s, and calls the functions below.
 *
 * All of it is on the program's loop, but for the works (mc_work()).
 */

#ifndef __PNUT_OS_MESHCORE_MC_H
#define __PNUT_OS_MESHCORE_MC_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/crypto.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/mesh_provider.pnut.h"
#include "pnut/meshcore.settings.h"
#include "pnut/radio.pnut.h"
#include "pnut/radio.topics.h"
#include "pnut/time.topics.h"

#include "mc_advert.h"
#include "mc_channel.h"
#include "mc_peers.h"
#include "mc_presets.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC_CHANNELS    32         /* Channels, the public one among them */
#define MC_TASKS       4          /* Orders that change the keys or the
                                   * channels, one done at a time */
#define MC_REPORTS     24         /* Reports the layer has not answered */
#define MC_RECEIVED    2          /* Texts it has not answered */
#define MC_HEARD       2          /* Nodes it has not answered */
#define MC_WORKS       4          /* Works of each kind waiting */
#define MC_WORK_BODY   256        /* A work's data, in bytes */

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_s;
struct mc_traffic_s;

/* What is heard and what is sent, as this file calls it: at any time after
 * the module's start, one call after another, each with config's arg.  One
 * left NULL is not told.  What a pointer points to is good for the call
 * alone.  Each may call any function below.  A connection may turn out to be
 * lost in there: then stop(), or radio(), is told before that function
 * returns.
 */

struct mc_ops_s
{
  /* The order to run, once: the radio is opened from now on, and radio()
   * says when it is
   */

  CODE void (*run)(FAR void *arg);

  /* Everything is over: the order to stop, or the layer is gone, or the
   * program ends; also where it did not run.  Every text, try, receipt and
   * timer is dropped, and none of it reported.  The works are dropped
   * already, and no received() comes for a text of before.  Right after
   * this, before anything else, come radio(false), if the radio was on, and
   * then answer(), for a packet that Radio has not answered.
   */

  CODE void (*stop)(FAR void *arg);

  /* The owner has another node from now on, or the first.  All that was
   * ordered before is dropped, as in stop(), and it goes on running: the
   * radio stays open.  The nodes' secrets and ways, and the works, are
   * dropped already, and no received() comes for a text of before.  Radio's
   * answer to a packet on its way comes when it comes.
   */

  CODE void (*renewed)(FAR void *arg);

  /* The radio is open, on the channel of mc->preset; or it is not (any
   * more), and a text waits until it is.  It is off for a moment as well to
   * be set up anew, and the preset may be another after that.
   */

  CODE void (*radio)(FAR void *arg, bool on);

  /* Whether Radio sends now: there is a region, and no airplane mode.  Told
   * each time its topic comes, changed or not; it is in mc->allowed too.
   */

  CODE void (*allowed)(FAR void *arg, bool allowed);

  /* Whether the clock is known, so that an advert may carry its time.  Told
   * each time the topic time comes, changed or not; it is in mc->clock too.
   */

  CODE void (*clock)(FAR void *arg, bool known);

  /* The owner's settings were read or changed, mc->settings.values.  The
   * radio's are this file's to see to.
   */

  CODE void (*settings)(FAR void *arg);

  /* A packet heard, one with a crc_error too */

  CODE void (*heard)(FAR void *arg, FAR const pnut_radio_packet_t *packet);

  /* Radio's answer to a packet, once for each mc_send() that returned OK, as
   * mc_queue_answer() takes it
   */

  CODE void (*answer)(FAR void *arg, int result, uint32_t air_us,
                      uint32_t wait_s);

  /* The layer's orders of these names (pnut/mesh_provider.proto).  A text
   * may come while the radio is not open.
   */

  CODE void (*text)(FAR void *arg, FAR const pnut_mesh_provider_text_t *in);
  CODE void (*give_up)(FAR void *arg, uint32_t order);
  CODE void (*stored)(FAR void *arg, FAR const char *key, bool kept);
  CODE void (*advertise)(FAR void *arg, uint32_t order, bool neighbours);

  /* The layer's answer to mc_received(), by the caller's number: it took the
   * text, and stored() says later what became of it; or it had no room, and
   * another copy of the packet may be tried.  Not told once stop() or
   * renewed() was: numbers may begin anew after either.
   */

  CODE void (*received)(FAR void *arg, uint32_t number, bool taken);
};

struct mc_config_s
{
  uint16_t nodes;                 /* The nodes it knows at once: as many as
                                   * the layer keeps for a mesh */

  /* What is heard and sent, in the place of the provider's own
   * (mc_traffic.h), which NULL is: a test's.  It stays the caller's, and
   * stays there.
   */

  FAR const struct mc_ops_s *ops;
  FAR void *arg;

  /* The tests' own: how long a second of this file's waits is, in ms (0:
   * 1000); the clocks of mc_now() and mc_wall() (NULL: the system's); and
   * where random bytes come from, a new identity's among them (NULL:
   * pnut_random())
   */

  uint32_t second;
  CODE uint64_t (*now)(void);
  CODE int64_t (*wall)(void);
  CODE int (*random)(FAR void *buf, size_t len);
};

/* Where it stands with the layer */

enum mc_state_e
{
  MC_AWAY = 0,                    /* Not connected: nothing is known */
  MC_ATTACHING,                   /* Attach asked, or to be asked again */
  MC_CHECKING,                    /* The public key being made */
  MC_ATTACHED                     /* Learning, or its orders come */
};

/* ... and with Radio */

enum mc_radio_e
{
  MC_RADIO_REST = 0,              /* Not wanted: no client of Radio's */
  MC_RADIO_OPENING,               /* To be opened, or asked */
  MC_RADIO_ON
};

/* Something to do later: one timer of the loop's for all of them */

enum mc_due_e
{
  MC_DUE_LINK = 0,                /* Connect, attach or learn again */
  MC_DUE_CHANNELS,                /* Tell the channels again */
  MC_DUE_REPORT,
  MC_DUE_RADIO,                   /* Open the radio again */
  MC_DUE_TUNE,                    /* Set it up again */
  MC_DUES
};

/* A wait that doubles while one failure follows another */

struct mc_wait_s
{
  uint32_t s;
  uint64_t last;                  /* The last failure, ms */
};

/* An order that changes the keys or the channels */

enum mc_task_e
{
  MC_TASK_ADD = 0,
  MC_TASK_REMOVE,
  MC_TASK_KEYS
};

struct mc_task_s
{
  uint8_t kind;                   /* enum mc_task_e */
  uint32_t order;
  char channel[sizeof(((FAR pnut_mesh_channel_t *)0)->id)];
};

/* A piece of work for the worker: run on it, with the body alone; then done
 * on the loop
 */

typedef CODE void (*mc_work_run_t)(FAR void *body);
typedef CODE void (*mc_work_done_t)(FAR struct mc_s *mc, FAR void *body);

struct mc_work_s
{
  bool used;
  bool own;                       /* Of the owner's keys: this file's */
  bool dropped;                   /* Running, and nobody wants it now */
  mc_work_run_t run;
  mc_work_done_t done;
  union
  {
    uint64_t align;
    uint8_t bytes[MC_WORK_BODY];
  } body;
};

/* Those of a kind that wait: the first one first */

struct mc_works_s
{
  struct mc_work_s works[MC_WORKS + 1];
  uint8_t count;
};

/* A text the layer has not answered yet */

struct mc_received_s
{
  FAR struct mc_s *mc;
  bool used;
  bool over;                      /* Its answer is told to nobody */
  uint32_t number;
};

/* What the radio is set up with */

struct mc_tuned_s
{
  FAR const struct mc_preset_s *preset;
  uint32_t coding_rate;
  int32_t power;
};

/* The provider: about 17 KB, and the table of nodes, on the heap */

struct mc_s
{
  struct pnut_module_s module;    /* First */
  struct mc_config_s config;

  /* What there is to know, for what is heard and sent: to read, but where
   * it says otherwise.  The keys and secrets among it are never logged, and
   * are gone, wiped, when the layer is.
   */

  bool identity;                  /* The owner has a node; without one the
                                   * next three are empty */
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  char name[MC_ADVERT_NAME];      /* As the owner set it, but 31 bytes at
                                   * most, or made of the key */

  /* The channels, and the nodes, which mc_peers.h changes.  Both change as
   * the layer orders, between any two calls of struct mc_ops_s: whoever
   * waits for something keeps an id, never a place or a pointer.
   */

  struct mc_channel_s channels[MC_CHANNELS];
  uint8_t nchannels;
  struct mc_peers_s peers;

  struct pnut_meshcore_settings_s settings;
  FAR const struct mc_preset_s *preset;   /* The radio's, while it is on;
                                           * NULL before the first time */
  bool allowed;
  bool clock;

  /* Times that outlast a restart, as pnut/mesh_provider.proto has them:
   * whoever sends changes them, then calls mc_own_node().  They stay when
   * the layer goes, and it takes none of them back when it comes again.
   */

  int64_t advert_last;
  int64_t advert_mesh;
  int64_t text_last;

  /* This file's own */

  FAR const struct mc_ops_s *ops;
  FAR struct mc_traffic_s *traffic;       /* What is heard and sent, but for
                                           * a test's own */
  FAR struct mc_peer_s *table;
  FAR struct pnut_timer_s *timer;
  uint64_t due[MC_DUES];

  /* The layer.  One call at a time learns from it, and one at a time does
   * the tasks; the reports go one after another.
   */

  struct pnut_mesh_provider_client_s layer;
  bool connecting;                /* There is a client */
  char own_name[MC_ADVERT_NAME];  /* As Start had it, or empty */
  uint8_t state;                  /* enum mc_state_e */
  bool refused;                   /* The log has been told of it */
  struct mc_wait_s wait;
  uint8_t todo;                   /* What to learn or tell, a bit each */
  uint8_t asking;                 /* The one under way */
  bool again;                     /* The nodes changed as they were read */
  uint32_t channels_from;         /* The page the reading is at */
  uint32_t nodes_from;
  bool relist;                    /* The layer's list is not ours */
  bool learnt;
  uint8_t orders;                 /* 0, 1 once asked for, 2 open */
  uint16_t stream;
  bool running;                   /* Ordered to */

  struct mc_task_s tasks[MC_TASKS];
  uint8_t ntasks;
  bool tasking;                   /* The first is under way */
  bool renewing;                  /* The owner's new node is to be told */
  struct mc_channel_s added;
  uint8_t made[PNUT_ED25519_SECRET];
  uint8_t made_pub[PNUT_ED25519_PUBLIC];
  pnut_mesh_provider_channels_request_t list;

  pnut_mesh_provider_report_request_t reports[MC_REPORTS];
  uint8_t nreports;
  bool reporting;
  struct mc_received_s received[MC_RECEIVED];
  uint8_t nheard;

  /* Radio */

  struct pnut_radio_client_s radio;
  uint8_t radio_state;            /* enum mc_radio_e */
  bool radio_asked;               /* Open is not answered yet */
  bool radio_told;                /* radio() has been told that it is on */
  bool by_choice;                 /* Refused for the owner's choice: a
                                   * change of the topic may end that */
  bool by_setup;                  /* ... for its settings, or a failure */
  uint32_t radio_code;            /* The refusal the log was told of */
  bool radio_silent;              /* ... and that Radio says nothing */
  bool tune_refused;              /* ... and that it refuses the settings */
  uint16_t radio_stream;
  struct mc_wait_s radio_wait;
  bool sending;
  bool tuning;                    /* Configure is not answered yet */
  struct mc_tuned_s tuned;
  struct mc_tuned_s tune;         /* What was asked for */
  struct pnut_radio_info_reader_s radio_topic;
  bool radio_reading;
  struct pnut_time_change_reader_s time_topic;
  bool time_reading;
  bool settings_open;
  bool settled;                   /* The settings have been read */

  /* The worker: what a text waits for, then all else */

  struct mc_works_s works[2];
  struct mc_work_s work;          /* The one running */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_init, mc_deinit
 *
 * Description:
 *   Set the provider up, as a module to add to a loop with a worker.
 *
 *   mc_deinit() is called after the loop is destroyed, once the module was
 *   added to it: a work that ran until then may have left keys.
 *
 ****************************************************************************/

void mc_init(FAR struct mc_s *mc, FAR const struct mc_config_s *config);
void mc_deinit(FAR struct mc_s *mc);

/****************************************************************************
 * Name: mc_now, mc_wall
 *
 * Returned Value:
 *   mc_now(): the monotonic clock in ms, by which Radio says when a packet
 *   ended.  mc_wall(): the time of day, in seconds since 1970, which is
 *   right only while mc->clock is set.
 *
 ****************************************************************************/

uint64_t mc_now(FAR const struct mc_s *mc);
int64_t mc_wall(FAR const struct mc_s *mc);

/****************************************************************************
 * Name: mc_node_key, mc_node_id
 *
 * Description:
 *   A node's public key, PNUT_ED25519_PUBLIC bytes, from its id as the layer
 *   writes it, and the id made of the key, PNUT_NODE_ID_MAX bytes with its
 *   NUL.
 *
 * Returned Value:
 *   mc_node_key(): whether the id is one of MeshCore's.  That says nothing
 *   of whether the key is one: mc_crypt_shared() does.
 *
 ****************************************************************************/

bool mc_node_key(FAR const char *id, FAR uint8_t *key);
void mc_node_id(FAR const uint8_t *key, FAR char *id);

/****************************************************************************
 * Name: mc_send
 *
 * Description:
 *   A packet to Radio's Send, copied.  One at a time: its answer comes to
 *   answer(), within 14 s, never within this call.
 *
 * Input Parameters:
 *   spare - A packet nobody waits for (pnut/radio.proto).
 *
 * Returned Value:
 *   Zero (OK); -EAGAIN while the radio is not open, or is being set up, and
 *   while another packet is not answered; -EINVAL for one that is empty or
 *   over 255 bytes; another negated errno value when the call could not be
 *   made.  After an error no answer comes.
 *
 ****************************************************************************/

int mc_send(FAR struct mc_s *mc, FAR const uint8_t *data, size_t len,
            bool spare);

/****************************************************************************
 * Name: mc_heard, mc_received
 *
 * Description:
 *   A node that told of itself, or a text that came, to the layer
 *   (pnut/mesh_provider.proto).  What the layer says of a node is not told;
 *   of a text, to received(), with the caller's number, never within this
 *   call.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY while as many as may be are not answered, MC_HEARD or
 *   MC_RECEIVED: a node is told of the next time, and a text's packet is
 *   treated as one the layer had no room for; another negated errno value
 *   when the call could not be made.  After an error received() does not
 *   come.
 *
 ****************************************************************************/

int mc_heard(FAR struct mc_s *mc,
             FAR const pnut_mesh_provider_heard_request_t *in);
int mc_received(FAR struct mc_s *mc,
                FAR const pnut_mesh_provider_received_request_t *in,
                uint32_t number);

/****************************************************************************
 * Name: mc_report
 *
 * Description:
 *   What became of an order, to the layer.  They go in the order given,
 *   each until the layer has answered it; those not told yet when the layer
 *   goes are over.  Those that wait as it orders to stop, or keeps a new
 *   identity, still go: it does not mind an order it no longer knows.
 *
 * Returned Value:
 *   Zero (OK); -ENOTCONN while the layer is not there; -ENOSPC when
 *   MC_REPORTS wait already, which only a layer that answers nothing brings
 *   about.
 *
 ****************************************************************************/

int mc_report(FAR struct mc_s *mc,
              FAR const pnut_mesh_provider_report_request_t *in);

/****************************************************************************
 * Name: mc_own_node, mc_know
 *
 * Description:
 *   mc_own_node() tells the layer of the owner's node again, with the times
 *   of struct mc_s, soon: several calls may become one.
 *
 *   mc_know() has the layer's nodes read again, whole, as the order
 *   nodes_changed does: after mc_peers_keep() found no room (mc_peers.h).
 *
 ****************************************************************************/

void mc_own_node(FAR struct mc_s *mc);
void mc_know(FAR struct mc_s *mc);

/****************************************************************************
 * Name: mc_work
 *
 * Description:
 *   Have something slow done on the worker, one at a time: first what a
 *   text waits for, a secret shared with a node; then all else, the
 *   signatures of adverts.  The body is copied, and wiped at the end.
 *
 *   Everything that waits, and the one running, is dropped when stop() or
 *   renewed() is told, just before: its done is not called.
 *
 * Input Parameters:
 *   first - A text waits for it.
 *   run   - On the worker: it reads and changes the body alone.
 *   done  - On the loop, with the body as run left it.
 *   body  - What run needs, a copy of the owner's secret key too, and what
 *           done has to know again.
 *   len   - Its size, MC_WORK_BODY at most.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY with MC_WORKS of its kind waiting; -EINVAL for a
 *   body that is too large; another negated errno value when the loop has
 *   no worker.
 *
 ****************************************************************************/

int mc_work(FAR struct mc_s *mc, bool first, mc_work_run_t run,
            mc_work_done_t done, FAR const void *body, size_t len);

#endif /* __PNUT_OS_MESHCORE_MC_H */
