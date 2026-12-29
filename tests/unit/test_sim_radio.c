/****************************************************************************
 * pnut-os/tests/unit/test_sim_radio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The simulator's LoRa radio (RFC 0022), whose air is a file: what a radio
 * hears of the packets there, by its configuration, its listening, the
 * signal, the packets on the air at the same time and the file's rules;
 * and Radio (RFC 0034) with it, talking to a second radio.  Two whole
 * radios programs do in the simulator's own tests (tools/sim-lora-test.py).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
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

#include "pnut/settings.pnut.h"

#include "packetradio.h"
#include "settings.h"
#include "sim_radio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define START            UINT64_C(1000000)   /* The tests' own clock's */
#define HZ               869618000

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* Radio with a simulated radio, and a second simulated radio beside it */

struct duo_s
{
  FAR struct pnut_loop_s *loop;
  struct pnut_module_s module;
  struct settings_s settings;
  struct radio_s radio;
  struct radio_part_s part;
  struct sim_radio_s sim;
  struct sim_radio_s peer;
  struct pnut_radio_client_s client;
  struct pnut_settings_client_s set;
  int step;
  bool waiting;
  int status;
  uint32_t air_us;
  uint16_t stream;
  int ngot;
  pnut_radio_packet_t got;        /* The last heard */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];
static char g_air[96];
static uint64_t g_now;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t hand_now(void)
{
  return g_now;
}

static uint64_t tests_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return START + (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int setup(void **state)
{
  /* Short: Board's names of devices are, too */

  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-s-%d", (int)getpid());
  snprintf(g_air, sizeof(g_air), "%s/air", g_dir);
  g_now = START;
  return mkdir(g_dir, 0700);
}

static int teardown(void **state)
{
  char cmd[96];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  return system(cmd);
}

/* Text added to the air's file */

static void add(FAR const char *fmt, ...) printf_like(1, 2);

static void add(FAR const char *fmt, ...)
{
  char text[2048];
  va_list ap;
  int fd;
  int n;

  va_start(ap, fmt);
  n = vsnprintf(text, sizeof(text), fmt, ap);
  va_end(ap);
  assert_true(n > 0 && n < (int)sizeof(text));

  fd = open(g_air, O_WRONLY | O_APPEND | O_CREAT, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, text, n), n);
  close(fd);
}

/* A packet of radio 7's, of 5 bytes, which lasts 157 ms, with more words */

static void add_packet(uint64_t at, uint32_t n, FAR const char *more)
{
  add("packet at=%" PRIu64 " from=7 n=%" PRIu32 " hz=%d bw=62500 sf=8 "
      "data=0102030405%s%s\n", at, n, HZ, more[0] != '\0' ? " " : "", more);
}

static struct radio_lora_s config_of(uint8_t sf)
{
  struct radio_lora_s lora;

  memset(&lora, 0, sizeof(lora));
  assert_true(radio_bandwidth(62500, &lora.bw_hz, &lora.bw_code));
  lora.freq_hz   = HZ;
  lora.sf        = sf;
  lora.cr        = 5;
  lora.sync      = 0x12;
  lora.preamble  = 16;
  lora.power_dbm = 14;
  lora.crc       = true;
  lora.ldro      = radio_ldro(sf, lora.bw_hz);
  return lora;
}

static void listens(FAR struct sim_radio_s *sim, uint8_t sf)
{
  struct radio_lora_s lora = config_of(sf);

  assert_int_equal(g_radio_sim.setup(sim, &lora,
                                     PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS,
                                     0, 0), 0);
}

/* A radio on the air, listening at SF8, on the tests' own clock */

static void joins(FAR struct sim_radio_s *sim)
{
  sim_radio_init(sim, NULL, hand_now);
  assert_true(g_radio_sim.open(sim, g_air) >= 0);
  listens(sim, 8);
}

static void leaves(FAR struct sim_radio_s *sim)
{
  g_radio_sim.close(sim);
  sim_radio_deinit(sim);
}

/* How many packets a radio hears up to a moment; the last in *h */

static int hears(FAR struct sim_radio_s *sim, uint64_t until,
                 FAR struct radio_heard_s *h)
{
  int n = 0;

  g_now = until;
  while (g_radio_sim.receive(sim, h) == 1)
    {
      n++;
    }

  return n;
}

/* A sends and B hears it, at the packet's end and no sooner, as strong as
 * 110 dB of the way leave it; A does not hear itself
 */

static void test_sim_hears(void **state)
{
  static struct sim_radio_s a;
  static struct sim_radio_s b;
  struct radio_heard_s h;
  uint64_t before;

  joins(&a);
  joins(&b);
  assert_int_equal(a.ear.number, 1);
  assert_int_equal(b.ear.number, 2);

  before = tests_now();
  assert_int_equal(g_radio_sim.send(&a, (FAR const uint8_t *)"hello", 5),
                   0);
  assert_true(tests_now() - before >= 157);

  assert_int_equal(hears(&b, START + 156, &h), 0);
  assert_int_equal(hears(&b, START + 157, &h), 1);
  assert_int_equal(h.len, 5);
  assert_memory_equal(h.data, "hello", 5);
  assert_int_equal(h.rssi_dbm, -96);
  assert_int_equal(h.snr_cdb, 2400);
  assert_false(h.crc_error);
  assert_int_equal(hears(&b, START + 1000, &h), 0);
  assert_int_equal(hears(&a, START + 1000, &h), 0);

  assert_int_equal(g_radio_sim.send(&a, NULL, 0), -EINVAL);
  leaves(&a);
  leaves(&b);
}

/* Only a packet of the radio's own configuration is heard; the frequency
 * may be off by a quarter of the bandwidth, and the coding rate is the
 * packet's own, as its header says it
 */

static void test_sim_fits(void **state)
{
  static FAR const char * const others[] =
  {
    "sf=9", "bw=125000", "sync=0x34", "iq=1", "hz=869634000",
    "hz=869418000"
  };

  static struct sim_radio_s sim;
  struct radio_heard_s h;
  uint64_t at = START;
  size_t i;

  joins(&sim);
  for (i = 0; i < sizeof(others) / sizeof(others[0]); i++, at += 1000)
    {
      add_packet(at, i, others[i]);
      assert_int_equal(hears(&sim, at + 999, &h), 0);
    }

  add_packet(at, 100, "hz=869633000 pre=40 crc=0");
  assert_int_equal(hears(&sim, at + 999, &h), 1);

  for (i = 6; i <= 8; i++)
    {
      char rate[8];

      at += 1000;
      snprintf(rate, sizeof(rate), "cr=%zu", i);
      add_packet(at, 100 + i, rate);
      assert_int_equal(hears(&sim, at + 999, &h), 1);
    }

  leaves(&sim);
}

/* Two packets on the air at once: neither is heard.  One after the other,
 * at the same moment on another channel or at another spreading factor, or
 * with the other too weak here, they are.
 */

static void test_sim_collides(void **state)
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;

  joins(&sim);
  add_packet(START, 1, "");
  add_packet(START + 156, 2, "");
  assert_int_equal(hears(&sim, START + 900, &h), 0);

  add_packet(START + 1000, 3, "");
  add_packet(START + 1157, 4, "");
  assert_int_equal(hears(&sim, START + 1900, &h), 2);

  add_packet(START + 2000, 5, "");
  add_packet(START + 2000, 6, "sf=9");
  add_packet(START + 2000, 7, "hz=869680500");
  assert_int_equal(hears(&sim, START + 2900, &h), 1);

  /* Overlapping channels, another sync word */

  add_packet(START + 3000, 8, "");
  add_packet(START + 3100, 9, "hz=869650000 sync=0x34");
  assert_int_equal(hears(&sim, START + 3900, &h), 0);

  /* Radio 8 is far from here */

  add("rule from=8 path=200\n");
  add_packet(START + 4000, 10, "");
  add_packet(START + 4000, 11, "from=8");
  assert_int_equal(hears(&sim, START + 4900, &h), 1);

  /* The second's line comes late, the first heard already */

  add_packet(START + 5000, 12, "");
  assert_int_equal(hears(&sim, START + 5157, &h), 1);
  add_packet(START + 5100, 13, "");
  assert_int_equal(hears(&sim, START + 5900, &h), 0);
  leaves(&sim);
}

/* A radio that sends hears nothing meanwhile, whatever a rule for all says
 * of the way to itself; one that began to listen in a packet's midst does
 * not hear it, one in its preamble does (8 of its 16 symbols, 4 ms each)
 */

static void test_sim_listens(void **state)
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;

  joins(&sim);
  add_packet(START, 1, "");
  g_now = START + 60;
  listens(&sim, 8);
  assert_int_equal(hears(&sim, START + 900, &h), 0);

  add_packet(START + 1000, 2, "");
  g_now = START + 1032;
  listens(&sim, 8);
  assert_int_equal(hears(&sim, START + 1900, &h), 1);

  add("rule path=200\nrule from=7 path=110\n");
  g_now = START + 2000;
  assert_int_equal(g_radio_sim.send(&sim, (FAR const uint8_t *)"hello", 5),
                   0);
  add_packet(START + 2100, 3, "");
  assert_int_equal(hears(&sim, START + 2900, &h), 0);

  add_packet(START + 3000, 4, "");
  assert_int_equal(hears(&sim, START + 3900, &h), 1);
  leaves(&sim);
}

/* On a duty cycle, of 100 ms here, a preamble must last longer */

static void test_sim_duty_cycle(void **state)
{
  static struct sim_radio_s sim;
  struct radio_lora_s lora = config_of(8);
  struct radio_heard_s h;

  joins(&sim);
  assert_int_equal(
    g_radio_sim.setup(&sim, &lora, PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE,
                      20000, 80000), 0);
  add_packet(START, 1, "pre=24");
  assert_int_equal(hears(&sim, START + 900, &h), 0);
  add_packet(START + 1000, 2, "pre=25");
  assert_int_equal(hears(&sim, START + 1900, &h), 1);
  leaves(&sim);
}

/* The channel is busy while somebody else sends on it, and from 20 ms
 * before, for the copies' clocks: not with the radio itself, nor on another
 * channel
 */

static void test_sim_clear(void **state)
{
  static struct sim_radio_s sim;

  joins(&sim);
  assert_int_equal(g_radio_sim.clear(&sim), 1);
  add_packet(START, 1, "");
  assert_int_equal(g_radio_sim.clear(&sim), 0);
  g_now = START + 156;
  assert_int_equal(g_radio_sim.clear(&sim), 0);
  g_now = START + 157;
  assert_int_equal(g_radio_sim.clear(&sim), 1);

  add_packet(g_now, 2, "sf=9");
  add_packet(g_now, 3, "hz=869680500");
  add_packet(START + 500, 4, "");
  assert_int_equal(g_radio_sim.clear(&sim), 1);
  g_now = START + 479;
  assert_int_equal(g_radio_sim.clear(&sim), 1);
  g_now = START + 480;
  assert_int_equal(g_radio_sim.clear(&sim), 0);
  g_now = START + 700;

  assert_int_equal(g_radio_sim.send(&sim, (FAR const uint8_t *)"hello", 5),
                   0);
  assert_int_equal(g_radio_sim.clear(&sim), 1);
  leaves(&sim);
}

/* The signal: the way's loss and the noise, between two radios or for all,
 * a later rule before an earlier.  SF8 is heard down to 10 dB below the
 * noise, SF12 to 20.
 */

static void test_sim_signal(void **state)
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;

  joins(&sim);
  add("rule path=144\n");
  add_packet(START, 1, "");
  assert_int_equal(hears(&sim, START + 900, &h), 1);
  assert_int_equal(h.rssi_dbm, -130);
  assert_int_equal(h.snr_cdb, -975);

  add("rule path=145\n");
  add_packet(START + 1000, 2, "");
  assert_int_equal(hears(&sim, START + 1900, &h), 0);
  listens(&sim, 12);
  add_packet(START + 2000, 3, "sf=12");
  assert_int_equal(hears(&sim, START + 5000, &h), 1);
  listens(&sim, 8);

  add("rule from=7 to=2 path=50\n");
  add_packet(START + 6000, 4, "");
  assert_int_equal(hears(&sim, START + 6900, &h), 0);
  add("rule from=7 to=1 path=100\nrule from=8 path=60\n");
  add_packet(START + 7000, 5, "dbm=20");
  assert_int_equal(hears(&sim, START + 7900, &h), 1);
  assert_int_equal(h.rssi_dbm, -80);
  assert_int_equal(h.snr_cdb, 3175);

  add("rule noise=30\n");
  add_packet(START + 8000, 6, "");
  assert_int_equal(hears(&sim, START + 8900, &h), 1);
  assert_int_equal(h.rssi_dbm, -86);
  assert_int_equal(h.snr_cdb, 400);
  leaves(&sim);
}

/****************************************************************************
 * Name: lost
 *
 * Description:
 *   How many of 100 packets the radio of a number loses by a rule, and
 *   which, as bits.  A late one reads 25 at a time, once a rule for the
 *   packets after them is in the file too.
 *
 ****************************************************************************/

static int lost(FAR const char *rule, uint32_t number, bool late,
                uint32_t bits[4])
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;
  char data[16];
  int n = 100;
  int i;

  unlink(g_air);
  g_now = START;
  memset(bits, 0xff, 4 * sizeof(bits[0]));
  for (i = 1; i < (int)number; i++)
    {
      add("on\n");
    }

  joins(&sim);
  assert_int_equal(sim.ear.number, number);
  for (i = 0; i < 100; i++)
    {
      if (i % 25 == 0)
        {
          add("%s\n", rule);
        }

      snprintf(data, sizeof(data), "data=%02x", i);
      add_packet(START + 200 * i, i + 1, data);
      if (late && i % 25 < 24)
        {
          continue;
        }

      if (late)
        {
          add("rule path=300 lose=50 seed=99\nrule path=110\n");
        }

      g_now = START + 200 * i + 199;
      while (g_radio_sim.receive(&sim, &h) == 1)
        {
          bits[h.data[0] / 32] &= ~(1u << (h.data[0] % 32));
          n--;
        }
    }

  leaves(&sim);
  return n;
}

/* Packets lost: about as many as the rule says, the same ones for the same
 * seed, however late they are read, others for another seed or receiver
 */

static void test_sim_loses(void **state)
{
  uint32_t first[4];
  uint32_t again[4];
  uint32_t other[4];
  int n;

  n = lost("rule lose=30 seed=5", 1, false, first);
  assert_in_range(n, 15, 45);
  assert_int_equal(lost("rule lose=30 seed=5", 1, false, again), n);
  assert_memory_equal(first, again, sizeof(first));
  assert_int_equal(lost("rule lose=30 seed=5", 1, true, again), n);
  assert_memory_equal(first, again, sizeof(first));
  lost("rule lose=30 seed=6", 1, false, other);
  assert_memory_not_equal(first, other, sizeof(first));
  lost("rule lose=30 seed=5", 2, false, other);
  assert_memory_not_equal(first, other, sizeof(first));
  assert_int_equal(lost("rule lose=100", 1, false, other), 100);
  assert_int_equal(lost("rule lose=0\nrule lose=100 from=8", 1, false,
                        other), 0);
}

/* A rule is for the packets after it in the file, and for them alone,
 * whenever the radio reads them: also when it joins after them
 */

static void test_sim_rules(void **state)
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;

  add("on\nrule to=2 path=200\n");
  add_packet(START, 1, "");
  add("rule to=2 path=100\n");
  add_packet(START + 1000, 2, "");
  joins(&sim);
  assert_int_equal(sim.ear.number, 2);
  assert_int_equal(hears(&sim, START + 1900, &h), 1);
  assert_int_equal(h.rssi_dbm, -86);

  add_packet(START + 2000, 3, "");
  add("rule path=200\n");
  add_packet(START + 3000, 4, "");
  add("rule path=110\n");
  assert_int_equal(hears(&sim, START + 3900, &h), 1);
  assert_int_equal(h.rssi_dbm, -86);

  /* What collides, and what makes the channel busy, goes by them too */

  add("rule from=8 path=200\n");
  add_packet(START + 4000, 5, "");
  add_packet(START + 4000, 6, "from=8");
  add("rule from=8 path=100\n");
  assert_int_equal(hears(&sim, START + 4900, &h), 1);
  assert_int_equal(h.rssi_dbm, -96);

  add("rule path=200\n");
  add_packet(START + 5000, 7, "");
  add("rule path=110\n");
  g_now = START + 5000;
  assert_int_equal(g_radio_sim.clear(&sim), 1);
  leaves(&sim);
}

/* 40 packets of 85 ms on another channel, from a moment on, the radio
 * looking at each; whether its own channel is clear meanwhile
 */

static void others_send(FAR struct sim_radio_s *sim, uint64_t at, int clear)
{
  struct radio_heard_s h;
  int i;

  for (i = 0; i < 40; i++)
    {
      add_packet(at + 30 * i, i, "from=8 sf=7 hz=869400000");
      g_now = at + 30 * i;
      assert_int_equal(g_radio_sim.clear(sim), clear);
      assert_int_equal(sim->odd, 0);
      assert_int_equal(g_radio_sim.receive(sim, &h), 0);
    }
}

/* However many packets come meanwhile on other channels, one still on the
 * air is not forgotten, nor what was on the air with it; and a long one on
 * another channel keeps no room from those heard meanwhile
 */

static void test_sim_long(void **state)
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;
  int i;

  joins(&sim);
  listens(&sim, 12);
  add_packet(START, 1, "sf=12");
  others_send(&sim, START + 10, 0);
  assert_int_equal(hears(&sim, START + 9000, &h), 1);

  /* 14 s, and another of 2 s near its beginning: they collide */

  add_packet(START + 10000, 2, "sf=12 pre=200");
  add_packet(START + 10100, 3, "sf=12");
  assert_int_equal(hears(&sim, START + 13000, &h), 0);
  others_send(&sim, START + 13000, 0);
  assert_int_equal(hears(&sim, START + 29000, &h), 0);

  /* The radio itself, number 1, sent near its beginning */

  add_packet(START + 30000, 4, "sf=12 pre=200");
  add_packet(START + 30100, 1, "from=1 sf=7 hz=869400000");
  assert_int_equal(hears(&sim, START + 33000, &h), 0);
  others_send(&sim, START + 33000, 0);
  assert_int_equal(hears(&sim, START + 49000, &h), 0);

  listens(&sim, 8);
  add_packet(START + 50000, 5, "sf=12 pre=200 hz=869400000");
  for (i = 0; i < 40; i++)
    {
      add_packet(START + 50000 + 200 * i, i, "");
      assert_int_equal(hears(&sim, START + 50000 + 200 * i + 199, &h), 1);
    }

  leaves(&sim);
}

/* Packets written down beforehand: 32 of them, whoever they are for, and a
 * line for which there is no room is told.  What was sent before the radio
 * joined takes none.
 */

static void test_sim_script(void **state)
{
  static struct sim_radio_s sim;
  static struct sim_air_s air;
  struct radio_heard_s h;
  char data[16];
  int i;

  sim_air_init(&air);
  assert_null(sim_air_ended(&air, START));

  for (i = 0; i < 40; i++)
    {
      add_packet(START - 10000 + 200 * i, i, "");
    }

  joins(&sim);
  for (i = 0; i < 32; i++)
    {
      snprintf(data, sizeof(data), "data=%02x", i);
      add_packet(START + 200 * i, i, data);
    }

  assert_int_equal(g_radio_sim.clear(&sim), 0);
  assert_int_equal(sim.odd, 0);
  add_packet(START + 200 * i, i, "data=ff");
  assert_int_equal(g_radio_sim.clear(&sim), 0);
  assert_int_equal(sim.odd, sim.pos);

  /* Once some have ended there is room, and each comes in its turn */

  assert_int_equal(hears(&sim, START + 999, &h), 5);
  assert_int_equal(h.data[0], 4);
  for (; i < 37; i++)
    {
      snprintf(data, sizeof(data), "data=%02x", i);
      add_packet(START + 200 * i, i, data);
    }

  g_now = START + 20000;
  for (i = 5; i < 37; i++)
    {
      assert_int_equal(g_radio_sim.receive(&sim, &h), 1);
      assert_int_equal(h.data[0], i);
    }

  assert_int_equal(g_radio_sim.receive(&sim, &h), 0);
  for (i = 0; i < 33; i++)
    {
      assert_int_equal(sim.odd, 0);
      add_packet(START + 30000 + 200 * i, i, "sync=0x34");
      assert_int_equal(g_radio_sim.clear(&sim), 1);
    }

  assert_int_equal(sim.odd, sim.pos);
  leaves(&sim);
}

/* A packet damaged: one bit wrong, told by its CRC, if it has one */

static void test_sim_damages(void **state)
{
  static const uint8_t data[] =
  {
    1, 2, 3, 4, 5
  };

  static struct sim_radio_s sim;
  struct radio_heard_s h;
  int wrong;
  int pass;
  int i;

  joins(&sim);
  add("rule damage=100\n");
  for (pass = 0; pass < 2; pass++)
    {
      add_packet(START + 1000 * pass, pass, pass == 0 ? "" : "crc=0");
      assert_int_equal(hears(&sim, START + 1000 * pass + 900, &h), 1);
      assert_int_equal(h.crc_error, pass == 0);
      for (wrong = 0, i = 0; i < 5; i++)
        {
          wrong += __builtin_popcount(h.data[i] ^ data[i]);
        }

      assert_int_equal(wrong, 1);
    }

  leaves(&sim);
}

/* Lines that say nothing that can be used are passed over, and a line is
 * taken once its end is there
 */

static void test_sim_lines(void **state)
{
  static FAR const char * const odd[] =
  {
    "", "# a remark", "hello", "packet", "packet at=1",
    "packet at=1000000 hz=869618000 bw=62500 sf=8",
    "packet at=1000000 hz=869618000 bw=62500 sf=8 data=",
    "packet at=1000000 hz=869618000 bw=62500 sf=8 data=0",
    "packet at=1000000 hz=869618000 bw=62500 sf=8 data=0g",
    "packet at=1000000 hz=869618000 bw=60000 sf=8 data=00",
    "packet at=1000000 hz=869618000 bw=62500 sf=13 data=00",
    "packet at=1000000 hz=869618000 bw=62500 sf=8 data=00 more=1",
    "packet at=1000000 hz=869618000 bw=62500 sf=8 data=00 more",
    "rule lose=101", "rule lose", "rule loose=1"
  };

  static struct sim_radio_s sim;
  struct radio_heard_s h;
  char text[4001];
  size_t i;

  joins(&sim);
  for (i = 0; i < sizeof(odd) / sizeof(odd[0]); i++)
    {
      add("%s\n", odd[i]);
    }

  memset(text, 'x', sizeof(text));
  for (i = 0; i < 4; i++)
    {
      add("%.1000s", text);
    }

  assert_int_equal(hears(&sim, START + 500, &h), 0);
  add("\npacket at=%" PRIu64 " hz=%d bw=62500 sf=8 da", START + 1000, HZ);
  assert_int_equal(hears(&sim, START + 1900, &h), 0);
  add("ta=0102\n");
  assert_int_equal(hears(&sim, START + 1901, &h), 1);
  assert_int_equal(h.len, 2);
  leaves(&sim);
}

/* A radio keeps its number when it is opened again, and joins anew a file
 * made since: the number it had may be another radio's there
 */

static void test_sim_numbers(void **state)
{
  static struct sim_radio_s a;
  static struct sim_radio_s b;
  struct radio_heard_s h;

  joins(&a);
  joins(&b);
  add("rule to=2 lose=100\n");
  g_radio_sim.close(&b);
  add_packet(START, 1, "");
  g_now = START + 500;
  assert_true(g_radio_sim.open(&b, g_air) >= 0);
  listens(&b, 8);
  assert_int_equal(b.ear.number, 2);
  add_packet(START + 1000, 2, "");
  assert_int_equal(hears(&b, START + 1900, &h), 0);

  g_radio_sim.close(&a);
  g_radio_sim.close(&b);
  assert_int_equal(unlink(g_air), 0);
  assert_true(g_radio_sim.open(&b, g_air) >= 0);
  assert_true(g_radio_sim.open(&a, g_air) >= 0);
  assert_int_equal(b.ear.number, 1);
  assert_int_equal(a.ear.number, 2);

  /* The rules went with the file */

  add_packet(START + 2000, 3, "");
  assert_int_equal(hears(&b, START + 2900, &h), 1);
  leaves(&a);
  leaves(&b);

  sim_radio_init(&a, NULL, hand_now);
  assert_int_equal(g_radio_sim.open(&a, "/tmp/pnut-no-such-folder/air"),
                   -ENOENT);
  sim_radio_deinit(&a);
}

/* The air's file emptied or removed under a radio: it knows, hears nothing
 * more, and opened again it joins the new one, though that is as long by
 * then
 */

static void test_sim_gone(void **state)
{
  static struct sim_radio_s sim;
  struct radio_heard_s h;
  int i;

  for (i = 0; i < 2; i++)
    {
      joins(&sim);
      add_packet(g_now, 1, "");
      assert_int_equal(hears(&sim, g_now + 900, &h), 1);
      assert_false(sim.gone);

      assert_int_equal(i == 0 ? truncate(g_air, 0) : unlink(g_air), 0);
      add("on\n");
      assert_int_equal(hears(&sim, g_now + 100, &h), 0);
      assert_true(sim.gone);

      /* Longer than it was, it has nothing for this radio all the same */

      add_packet(g_now - 5000, 1, "");
      add_packet(g_now - 5000, 1, "");
      add_packet(g_now, 1, "");
      assert_int_equal(hears(&sim, g_now + 900, &h), 0);

      g_radio_sim.close(&sim);
      assert_true(g_radio_sim.open(&sim, g_air) >= 0);
      listens(&sim, 8);
      assert_false(sim.gone);
      assert_int_equal(sim.ear.number, 2);
      add_packet(g_now, 2, "");
      assert_int_equal(hears(&sim, g_now + 900, &h), 1);
      leaves(&sim);
      unlink(g_air);
    }
}

/* Without a clock of the test's, both radios tell the time by the file,
 * the computer's: the first hears the second's packet once it has gone out
 */

static void test_sim_clock(void **state)
{
  static struct sim_radio_s a;
  static struct sim_radio_s b;
  struct radio_heard_s h;
  time_t before = time(NULL);
  int i;

  sim_radio_init(&a, NULL, NULL);
  sim_radio_init(&b, NULL, NULL);
  assert_true(g_radio_sim.open(&a, g_air) >= 0);
  assert_true(g_radio_sim.open(&b, g_air) >= 0);
  listens(&a, 8);
  listens(&b, 8);
  usleep(20000);
  assert_int_equal(g_radio_sim.receive(&a, &h), 0);
  assert_int_equal(g_radio_sim.send(&b, (FAR const uint8_t *)"hello", 5),
                   0);
  for (i = 0; i < 20 && g_radio_sim.receive(&a, &h) == 0; i++)
    {
      usleep(5000);
    }

  assert_in_range(i, 0, 19);
  assert_memory_equal(h.data, "hello", 5);
  assert_in_range(a.air.packets[0].start_ms / 1000, before - 1, before + 5);
  leaves(&a);
  leaves(&b);
}

/* Radio with the simulated radio: what it calls back */

static void duo_opened(FAR struct pnut_radio_client_s *client, int status,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct duo_s *t = arg;

  t->status  = status;
  t->waiting = false;
}

static void duo_item(FAR struct pnut_radio_client_s *client, int status,
                     FAR const pnut_radio_packet_t *item, FAR void *arg)
{
  FAR struct duo_s *t = arg;

  if (item != NULL)
    {
      t->got = *item;
      t->ngot++;
    }
}

static void duo_sent(FAR struct pnut_radio_client_s *client, int status,
                     FAR const pnut_radio_send_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct duo_s *t = arg;

  t->status  = status;
  t->air_us  = out != NULL ? out->air_us : 0;
  t->waiting = false;
}

static void duo_set(FAR struct pnut_settings_client_s *client, int status,
                    FAR const pnut_settings_reply_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct duo_s *t = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  t->waiting = false;
}

static void duo_send(FAR struct duo_s *t, FAR const char *text)
{
  pnut_radio_send_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.radio, "lora", sizeof(req.radio));
  req.data.size = strlen(text);
  memcpy(req.data.bytes, text, req.data.size);
  t->waiting = true;
  assert_int_equal(pnut_radio_send(&t->client, &req, 20000, duo_sent, t),
                   0);
}

/****************************************************************************
 * Name: duo_steps
 *
 * Description:
 *   The region set and the radio opened, the second radio's packet comes
 *   to the caller, and the caller's to the second radio.  While a third
 *   sends, for 0.47 s, Radio waits: the second radio hears the third's
 *   packet, then the caller's, which would else have destroyed it.
 *
 ****************************************************************************/

static bool duo_steps(FAR struct duo_s *t)
{
  pnut_settings_set_request_t set;
  pnut_radio_open_request_t open;
  struct radio_heard_s h;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (!pnut_settings_cache_ready(&t->radio.settings.cache))
          {
            return false;
          }

        memset(&set, 0, sizeof(set));
        strlcpy(set.owner, PNUT_RADIO_SETTINGS_OWNER, sizeof(set.owner));
        strlcpy(set.key, "region", sizeof(set.key));
        set.has_value         = true;
        set.value.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
        strlcpy(set.value.value.text, "EU868", sizeof(set.value.value.text));
        t->waiting = true;
        assert_int_equal(pnut_settings_set(&t->set, &set, 0, duo_set, t),
                         0);
        break;

      case 1:
        if (t->radio.plan == NULL)
          {
            return false;
          }

        memset(&open, 0, sizeof(open));
        strlcpy(open.radio, "lora", sizeof(open.radio));
        open.has_lora              = true;
        open.lora.frequency_hz     = HZ;
        open.lora.bandwidth_hz     = 62500;
        open.lora.spreading_factor = 8;
        open.lora.coding_rate      = 5;
        open.lora.sync_word        = 0x12;
        open.lora.preamble         = 16;
        open.lora.power_dbm        = 14;
        open.lora.crc              = true;
        t->waiting = true;
        assert_int_equal(pnut_radio_open(&t->client, &open, 8, 0, duo_opened,
                                         duo_item, t, &t->stream), 0);
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(g_radio_sim.send(&t->peer,
                                          (FAR const uint8_t *)"ping", 4),
                         0);
        break;

      case 3:
        if (t->ngot == 0)
          {
            return false;
          }

        assert_int_equal(t->got.data.size, 4);
        assert_memory_equal(t->got.data.bytes, "ping", 4);
        assert_int_equal(t->got.rssi_dbm, -96);
        assert_int_equal(t->got.snr_cdb, 2400);
        duo_send(t, "hello");
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->air_us, 156672);
        if (g_radio_sim.receive(&t->peer, &h) == 0)
          {
            return false;
          }

        assert_int_equal(h.len, 5);
        assert_memory_equal(h.data, "hello", 5);
        add_packet(tests_now(), 1, "pre=93");
        duo_send(t, "after");
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (g_radio_sim.receive(&t->peer, &h) == 0)
          {
            return false;
          }

        assert_int_equal(h.data[0], 1);
        break;

      case 6:
        if (g_radio_sim.receive(&t->peer, &h) == 0)
          {
            return false;
          }

        assert_memory_equal(h.data, "after", 5);
        assert_int_equal(t->ngot, 2);
        break;
    }

  t->step++;
  return true;
}

static void duo_tick(FAR struct pnut_loop_s *loop,
                     FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct duo_s *t = arg;

  if (duo_steps(t) && t->step > 6)
    {
      pnut_loop_stop(loop, 0);
    }
}

static void duo_timeout(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

static int duo_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct duo_s *t = (FAR struct duo_s *)
    ((FAR uint8_t *)module - offsetof(struct duo_s, module));

  assert_int_equal(pnut_radio_connect(loop, "radio", NULL, NULL,
                                      &t->client), 0);
  assert_int_equal(pnut_settings_connect(loop, SETTINGS_SERVICE, NULL, NULL,
                                         &t->set), 0);
  assert_int_equal(pnut_timer_start(loop, 20, 20, duo_tick, t, NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void duo_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct duo_s *t = (FAR struct duo_s *)
    ((FAR uint8_t *)module - offsetof(struct duo_s, module));

  pnut_radio_disconnect(&t->client);
  pnut_settings_disconnect(&t->set);
}

/* Radio's settings are the radios program's */

static int duo_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = "radios";
  return OK;
}

static bool duo_runs(FAR void *arg, FAR const char *program,
                     FAR const char *service)
{
  return true;
}

static void test_sim_radio(void **state)
{
  FAR struct duo_s *t = calloc(1, sizeof(*t));
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;
  struct radio_config_s rconfig;
  char sdir[80];
  int ret;

  assert_non_null(t);
  snprintf(sdir, sizeof(sdir), "%s/s", g_dir);
  assert_int_equal(mkdir(sdir, 0700), 0);

  strlcpy(t->part.name, "lora", sizeof(t->part.name));
  assert_true(strlcpy(t->part.device, g_air, sizeof(t->part.device)) <
              sizeof(t->part.device));
  t->part.min_hz  = 863000000;
  t->part.max_hz  = 870000000;
  t->part.min_dbm = -9;
  t->part.max_dbm = 22;

  pnut_loop_defaults(&config);
  config.rundir  = g_dir;
  config.fds    += 8;             /* Two programs' in one loop */
  config.workers = 1;
  config.jobs    = 2;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir              = sdir;
  sconfig.limits.owners    = 4;
  sconfig.limits.per_owner = 16;
  sconfig.limits.secrets   = 2;
  sconfig.delay            = 20;
  sconfig.who              = duo_who;
  sconfig.runs             = duo_runs;
  settings_init(&t->settings, &sconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->settings.module), 0);

  sim_radio_init(&t->sim, &t->radio.module, tests_now);
  sim_radio_init(&t->peer, NULL, tests_now);

  memset(&rconfig, 0, sizeof(rconfig));
  rconfig.ops  = &g_radio_sim;
  rconfig.arg  = &t->sim;
  rconfig.part = &t->part;
  radio_init(&t->radio, &rconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->radio.module), 0);

  assert_true(g_radio_sim.open(&t->peer, t->part.device) >= 0);
  listens(&t->peer, 8);

  t->module.name  = "test";
  t->module.start = duo_start;
  t->module.stop  = duo_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  assert_int_equal(pnut_timer_start(t->loop, 10000, 0, duo_timeout, t,
                                    NULL), 0);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  radio_deinit(&t->radio);
  settings_deinit(&t->settings);
  leaves(&t->peer);
  sim_radio_deinit(&t->sim);
  assert_int_equal(ret, 0);
  free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_sim_hears, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_fits, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_collides, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_listens, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_duty_cycle, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_clear, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_signal, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_loses, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_rules, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_long, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_script, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_damages, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_lines, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_numbers, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_gone, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_clock, setup, teardown),
    cmocka_unit_test_setup_teardown(test_sim_radio, setup, teardown),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}
