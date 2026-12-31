/****************************************************************************
 * pnut-os/tests/unit/mc_bench.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider on a bench (RFC 0039), for the tests of what it
 * hears and sends: the whole provider, a mesh layer and a Settings that do
 * what the test says, and the real Radio with the simulated radio, whose air
 * is a file.  The other nodes are the test itself, which writes their
 * packets into that file and reads the provider's there.
 *
 * The loop runs on a thread of its own, and only while the test waits: a
 * test reads from top to bottom, and may look into the provider and call it.
 * The test's clock can be moved ahead (mcb_skip()), for the waits of
 * minutes; the provider, Radio and the air have the same one.
 *
 * The nodes a, b, c and d and the channels 1, 2 and tag are the vectors'
 * (vectors/meshcore).  The provider is b, and knows a and c, whose ids begin
 * with the same byte; it has heard of none of the others.
 */

#ifndef __PNUT_OS_TESTS_UNIT_MC_BENCH_H
#define __PNUT_OS_TESTS_UNIT_MC_BENCH_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <setjmp.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/node.h>

#include "pnut/board.topics.h"
#include "pnut/settings.pnut.h"
#include "pnut/settings.topics.h"

#include "mc.h"
#include "mc_traffic.h"
#include "packetradio.h"
#include "sim_radio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MCB_NODES      16         /* The provider's table, if the test says
                                   * nothing else */
#define MCB_CALLS      512        /* Of each kind remembered */
#define MCB_PATIENCE   15000      /* A wait that takes longer has failed */

/* Wait until something is so, the loop running meanwhile */

#define UNTIL(b, so) \
  do \
    { \
      uint64_t until_ = mcb_real_ms() + MCB_PATIENCE; \
      while (!(so)) \
        { \
          if (mcb_real_ms() > until_) \
            { \
              fail_msg("line %d: never %s", __LINE__, #so); \
            } \
          mcb_turn(b); \
        } \
    } \
  while (0)

/* The provider's next packet on the air */

#define SENT(b, out)   UNTIL(b, mcb_sent(b, out))

/* A test with a bench of its own, that it begins itself */

#define MCB_TEST(test) \
  cmocka_unit_test_setup_teardown(test, mcb_setup, mcb_teardown)

/* Codes, shorter */

#define RESULT(name)   PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_ ## name
#define REASON(name)   PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_ ## name

/****************************************************************************
 * Public Types
 ****************************************************************************/

enum mcb_who_e
{
  A = 0,
  B,                              /* The provider's owner */
  C,
  D,
  E,                              /* From here on they are the bench's own */
  MCB_PEOPLE = E + 8
};

struct mcb_person_s
{
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  char id[PNUT_ED25519_PUBLIC * 2 + 1];
};

/* A packet: one of others' to put on the air, or one of the provider's */

struct mcb_packet_s
{
  uint8_t data[255];
  uint8_t len;
  uint64_t at;                    /* When it began, on the air */
  uint64_t ended;
  struct mc_packet_s frame;       /* Read, of one sent */
};

/* How the layer answers a text or a node */

enum mcb_how_e
{
  MCB_TAKES = 0,
  MCB_FULL,
  MCB_SILENT
};

struct mcb_s
{
  FAR struct pnut_loop_s *loop;
  pthread_t thread;
  int go[2];                      /* Pipes: the loop may run; it stopped */
  int stopped[2];
  bool ending;
  bool started;
  char dir[24];
  char air[32];
  FILE *file;                     /* The air, read up to here */
  uint32_t count;                 /* Packets put there */
  uint64_t free;                  /* Nothing is on the air from then on */
  int64_t wall;                   /* The time of day, before mcb_now() */

  struct pnut_module_s fakes;
  struct mc_s mc;
  struct mc_ops_s ops;            /* The provider's own, counted */
  int nheard;                     /* Packets that Radio gave it */
  uint32_t second;                /* struct mc_config_s's, */
  uint16_t nodes;                 /* and its nodes */

  /* The layer: what it keeps, what it was told, and what it does */

  struct pnut_mesh_provider_server_s layer;
  bool layer_up;
  struct pnut_stream_s orders;
  bool no_identity;
  int64_t advert_last;
  int64_t advert_mesh;
  int64_t text_last;
  int nnodes;                     /* Of the people but b, a and c first */
  int nreadings;                  /* Of them (KnownNodes) */
  int nchannels;                  /* Of the channels 1, 2 and tag */
  int received_how;               /* enum mcb_how_e */
  int heard_how;
  bool stores;                    /* A text taken is kept at once */
  int nreceived;
  pnut_mesh_provider_received_request_t received[MCB_CALLS];
  int ntold;                      /* Nodes told of (Heard) */
  pnut_mesh_provider_heard_request_t told[MCB_CALLS];
  int nreports;
  pnut_mesh_provider_report_request_t reports[MCB_CALLS];
  int nowns;                      /* OwnNodes, and the last */
  pnut_mesh_provider_own_node_request_t own;
  char order[256];                /* "text" and "node" as they came */
  bool hold_keys;                 /* Keys is not answered, */
  bool keys_held;                 /* and this is one that came */
  struct pnut_request_s keys;

  /* Settings, Radio, the topics */

  struct pnut_settings_server_s settings;
  FAR struct pnut_publisher_s *changes;
  uint32_t version;
  pnut_meshcore_settings_t values;
  char region[8];
  struct radio_s radio;
  struct radio_part_s part;
  struct sim_radio_s sim;
  int answers;                    /* What Radio says of each packet in the
                                   * place of its own, which goes out all
                                   * the same; 0: nothing */
  FAR struct pnut_publisher_s *time;
  FAR struct pnut_publisher_s *airplane;
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern struct mcb_person_s g_people[MCB_PEOPLE];
extern struct mc_channel_s g_channels[3];         /* 1, 2, tag */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The people and the channels, read from the vectors, once */

void mcb_people(void);

/* The computer's monotonic clock in ms, the test's, and the test's time of
 * day, seconds since 1970, which goes with it
 */

uint64_t mcb_real_ms(void);
uint64_t mcb_now(void);
int64_t mcb_wall(void);

/****************************************************************************
 * Name: mcb_new, mcb_begin, mcb_end, mcb_setup, mcb_teardown
 *
 * Description:
 *   A bench with the values that most tests want, to be changed before it
 *   begins; then the provider attached, ordered to run and on the air, with
 *   the clock not known, so that no advert goes; and its end.
 *   mcb_setup() and mcb_teardown() are the first and the last for
 *   MCB_TEST().
 *
 ****************************************************************************/

FAR struct mcb_s *mcb_new(void);
void mcb_begin(FAR struct mcb_s *b);
void mcb_end(FAR struct mcb_s *b);
int mcb_setup(void **state);
int mcb_teardown(void **state);

/* The program ends, and starts again: the layer and Radio stay */

void mcb_restart(FAR struct mcb_s *b);

/* The layer goes, and comes back */

void mcb_layer_goes(FAR struct mcb_s *b);
void mcb_layer_comes(FAR struct mcb_s *b);

/* The loop let run for a moment; for a time; and the test's clock moved
 * ahead, the provider told
 */

void mcb_turn(FAR struct mcb_s *b);
void mcb_pass(FAR struct mcb_s *b, uint32_t ms);
void mcb_skip(FAR struct mcb_s *b, uint32_t ms);

/* Nothing is under way in the provider but what waits for a time: no work,
 * no answer of the layer's, no packet
 */

bool mcb_idle(FAR struct mcb_s *b);

/* What the topics and the owner say */

void mcb_clock(FAR struct mcb_s *b, bool known);
void mcb_airplane(FAR struct mcb_s *b, bool on);
void mcb_settings(FAR struct mcb_s *b);

/* The layer's orders */

void mcb_run(FAR struct mcb_s *b, bool run);
void mcb_text(FAR struct mcb_s *b, uint32_t order, FAR const char *peer,
              FAR const char *text);
void mcb_give_up(FAR struct mcb_s *b, uint32_t order);
void mcb_stored(FAR struct mcb_s *b, FAR const char *key, bool kept);
void mcb_advertise(FAR struct mcb_s *b, uint32_t order, bool neighbours);
void mcb_make_keys(FAR struct mcb_s *b, uint32_t order);

/* The n-th report, from 1, is the last, and says this */

bool mcb_reported(FAR struct mcb_s *b, int n, uint32_t order, int result,
                  int reason);

/****************************************************************************
 * Name: mcb_air, mcb_hear, mcb_give
 *
 * Description:
 *   Another's packet on the air: it has just ended, if nothing else was on
 *   the air meanwhile.  mcb_hear() waits until the provider has it, and is
 *   idle again.  mcb_give() hands one to the provider without the air, for
 *   tests that have thousands.
 *
 ****************************************************************************/

void mcb_air(FAR struct mcb_s *b, FAR struct mcb_packet_s *p);
void mcb_hear(FAR struct mcb_s *b, FAR struct mcb_packet_s *p);
void mcb_give(FAR struct mcb_s *b, FAR const uint8_t *data, size_t len);

/* The next packet of the provider's in the air's file, if there is one */

bool mcb_sent(FAR struct mcb_s *b, FAR struct mcb_packet_s *p);

/****************************************************************************
 * Name: mcb_dm, mcb_line, mcb_advert, mcb_receipt, mcb_returned
 *
 * Description:
 *   Another's packets: a text to b, one into a channel, an advert, a receipt
 *   alone, a returned path to b with a receipt in it or none (NULL).  They
 *   go to everyone, from here; mcb_way() sends one on another way.
 *
 ****************************************************************************/

void mcb_dm(FAR struct mcb_packet_s *p, int from, uint32_t time, int attempt,
            FAR const char *text);
void mcb_line(FAR struct mcb_packet_s *p, int channel, uint32_t time,
              FAR const char *name, FAR const char *text);
void mcb_advert(FAR struct mcb_packet_s *p, int from, uint32_t time,
                FAR const char *name);
void mcb_receipt(FAR struct mcb_packet_s *p, FAR const uint8_t *receipt);
void mcb_returned(FAR struct mcb_packet_s *p, int from, uint8_t pathlen,
                  FAR const uint8_t *path, FAR const uint8_t *receipt);
void mcb_way(FAR struct mcb_packet_s *p, int way, uint8_t pathlen,
             FAR const uint8_t *path);

/****************************************************************************
 * Name: mcb_opened
 *
 * Description:
 *   A packet of b's opened by the node it is for.
 *
 * Returned Value:
 *   The inside's length, with its padding, in plain (MC_PACKET_PLAIN bytes);
 *   or a negated errno value.
 *
 ****************************************************************************/

int mcb_opened(FAR const struct mcb_packet_s *p, int to, FAR uint8_t *plain);

/* The receipt of a DM that b sent, as the node it is for makes it; and of a
 * DM to b, as b has to
 */

void mcb_receipt_of(FAR const struct mcb_packet_s *p, int to,
                    FAR uint8_t *receipt);

/****************************************************************************
 * Name: mcb_quiet, mcb_others
 *
 * Description:
 *   Whether no packet of b's goes out for a time, by the test's clock, which
 *   is moved ahead by it in steps.  And so many packets given to b that are
 *   nobody's, each another one: numbers from first on.
 *
 ****************************************************************************/

bool mcb_quiet(FAR struct mcb_s *b, uint32_t ms);
void mcb_others(FAR struct mcb_s *b, uint32_t first, int count);

/* Whether the provider's traffic has something of these bytes still */

bool mcb_has(FAR struct mcb_s *b, FAR const void *what, size_t len);

/* The provider's worker held by a work of the test's, and let go */

void mcb_hold(FAR struct mcb_s *b);
void mcb_let_go(FAR struct mcb_s *b);

/* The way that b knows to a node, -1 in pathlen for none; and one learned,
 * from a returned path of the node's that came along b's way to it
 */

FAR const uint8_t *mcb_path(FAR struct mcb_s *b, int who, FAR int *pathlen);
void mcb_learns(FAR struct mcb_s *b, int who, uint8_t pathlen,
                FAR const uint8_t *path);

/* A DM of b's opened by its node and read, and a text of b's in a channel:
 * words has MC_TEXT_HEARD + 1 bytes, and text is good until the next
 */

void mcb_reads(FAR const struct mcb_packet_s *p, int to,
               FAR struct mc_text_s *text, FAR char *words);
void mcb_reads_line(FAR const struct mcb_packet_s *p, int channel,
                    FAR struct mc_text_s *text, FAR char *words);

/****************************************************************************
 * Name: mcb_reads_advert, mcb_advert_within
 *
 * Description:
 *   An advert of b's: its node's, by this key, signed, named as the layer
 *   was told, to the neighbours or to everyone.  mcb_advert_within() waits
 *   for the next packet, which is one, for so long by the test's clock.
 *
 * Returned Value:
 *   The time it carries.
 *
 ****************************************************************************/

uint32_t mcb_reads_advert(FAR struct mcb_s *b,
                          FAR const struct mcb_packet_s *p,
                          FAR const uint8_t *pub, bool near);
uint32_t mcb_advert_within(FAR struct mcb_s *b, uint32_t ms, bool near);

#endif /* __PNUT_OS_TESTS_UNIT_MC_BENCH_H */
