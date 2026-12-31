/****************************************************************************
 * pnut-os/tests/unit/test_mc_announce.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The adverts of the owner's node (RFC 0039), on the bench of mc_bench.h:
 * when they go by themselves, and by hand.  The names here are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>

#include "mc_bench.h"
#include "mc_crypt.h"
#include "mc_packet.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define HOUR_MS     3600000u

/* The one to the neighbours, after all that it needs is there: 5 to 30 s,
 * by the bench's random bytes
 */

#define NEAR_MS     (5000 + UINT32_C(0xb3b2b1b0) % 25001)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: test_announce_start
 *
 * Description:
 *   None while the clock is not known, nor a region set, nor the radio
 *   open, nor on a plane.
 *   Then one to the neighbours, not at once, since many phones may hear of
 *   the time together; one across the mesh a minute after it at the
 *   soonest, with times of their own that the layer hears of; and the next
 *   across the mesh twelve hours after.
 *
 ****************************************************************************/

static void test_announce_start(void **state)
{
  FAR struct mcb_s *b = *state;
  uint32_t near;
  uint32_t mesh;
  int before;

  b->advert_last = mcb_wall() + 40;       /* By a clock before this one */
  mcb_begin(b);
  assert_true(mcb_quiet(b, 60000));
  strcpy(b->region, "unset");
  mcb_settings(b);
  mcb_clock(b, true);
  assert_true(mcb_quiet(b, 60000));
  strcpy(b->region, "EU868");
  mcb_settings(b);
  UNTIL(b, b->mc.allowed);
  assert_true(mcb_quiet(b, 4000));
  g_mc_traffic.radio(b->mc.traffic, false);
  assert_true(mcb_quiet(b, 60000));
  g_mc_traffic.radio(b->mc.traffic, true);
  assert_true(mcb_quiet(b, 4000));
  mcb_airplane(b, true);
  assert_true(mcb_quiet(b, 60000));
  before = b->nowns;
  mcb_airplane(b, false);
  assert_true(mcb_quiet(b, NEAR_MS - 1500));
  near = mcb_advert_within(b, 3000, true);
  UNTIL(b, mcb_idle(b) && b->nowns > before);
  assert_true(near > b->mc.text_last && near >= mcb_wall() - 2);
  assert_int_equal(b->advert_last, near);
  assert_int_equal(b->advert_mesh, 0);

  assert_true(mcb_quiet(b, 58000));
  mesh = mcb_advert_within(b, 5000, false);
  assert_true(mesh > near);
  UNTIL(b, b->advert_mesh != 0);
  assert_int_equal(b->advert_last, mesh);
  assert_int_equal(b->advert_mesh, mesh);
  assert_true(mcb_quiet(b, 11 * HOUR_MS));
  assert_true(mcb_quiet(b, HOUR_MS - 30000));
  assert_true(mcb_advert_within(b, 40000, false) > mesh);
}

/****************************************************************************
 * Name: test_announce_when
 *
 * Description:
 *   To the neighbours 5 to 30 s after all is there.  Across the mesh by what
 *   the layer kept of the last one, so that a restart brings none, and by
 *   the owner's hours, changed at any time; 0 is by hand alone.
 *
 ****************************************************************************/

static void test_announce_when(void **state)
{
  FAR struct mcb_s *b = *state;
  uint32_t last;

  assert_in_range(NEAR_MS, 5000, 30000);
  b->advert_mesh = mcb_wall() - 3600;
  b->advert_last = b->advert_mesh;
  mcb_begin(b);
  mcb_clock(b, true);
  assert_true(mcb_quiet(b, NEAR_MS - 1500));
  mcb_advert_within(b, 3000, true);
  assert_true(mcb_quiet(b, 10 * HOUR_MS));
  last = mcb_advert_within(b, HOUR_MS, false);

  b->values.advert_hours = 2;
  mcb_settings(b);
  assert_true(mcb_quiet(b, 2 * HOUR_MS - 60000));
  assert_true(mcb_advert_within(b, 70000, false) > last);
  b->values.advert_hours = 0;
  mcb_settings(b);
  assert_true(mcb_quiet(b, 100 * HOUR_MS));
  b->values.advert_hours = 168;
  mcb_settings(b);
  assert_true(mcb_quiet(b, 67 * HOUR_MS));
  mcb_advert_within(b, HOUR_MS, false);
}

/****************************************************************************
 * Name: test_announce_mesh
 *
 * Description:
 *   Across the mesh, one that Radio does not send is not made again before
 *   the next is due.  And by the time of the last one, which the layer
 *   keeps: a little ahead of the clock it was just now; far ahead it was a
 *   wrong clock's, and does not count.
 *
 ****************************************************************************/

static void test_announce_mesh(void **state)
{
  FAR struct mcb_s *b = *state;

  mcb_begin(b);
  mcb_clock(b, true);
  mcb_advert_within(b, 31000, true);
  assert_true(mcb_quiet(b, 58000));
  b->answers = PNUT_RADIO_ERROR_CODE_FAILED;
  mcb_advert_within(b, 5000, false);
  UNTIL(b, mcb_idle(b));
  assert_int_equal(b->advert_mesh, 0);
  b->answers = PNUT_RADIO_ERROR_CODE_NONE;
  assert_true(mcb_quiet(b, 12 * HOUR_MS - 60000));
  mcb_advert_within(b, 120000, false);
  UNTIL(b, mcb_idle(b) && b->advert_mesh != 0);

  b->advert_mesh = mcb_wall() + 300;
  mcb_restart(b);
  mcb_clock(b, true);
  mcb_advert_within(b, 31000, true);
  assert_true(mcb_quiet(b, 11 * HOUR_MS));

  b->advert_mesh = mcb_wall() + 100000;
  mcb_restart(b);
  mcb_clock(b, true);
  mcb_advert_within(b, 31000, true);
  mcb_advert_within(b, 63000, false);
}

/****************************************************************************
 * Name: test_announce_again
 *
 * Description:
 *   To the neighbours again after another preset, on its channel, and after
 *   a new identity, by its key; none of it across the mesh.  What was
 *   ordered before the new identity is over, unreported, and what is ordered
 *   after it is sent by the new one.
 *
 ****************************************************************************/

static void test_announce_again(void **state)
{
  FAR struct mcb_s *b = *state;
  uint8_t secret[MC_CRYPT_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  struct mc_packet_sealed_s s;
  uint8_t plain[MC_PACKET_PLAIN];

  b->advert_mesh = mcb_wall();
  mcb_begin(b);
  mcb_clock(b, true);
  mcb_advert_within(b, 30000, true);
  assert_true(mcb_quiet(b, 120000));
  strcpy(b->values.preset, "hungary");
  mcb_settings(b);
  UNTIL(b, b->mc.traffic->on &&
        strcmp(b->mc.preset->name, "hungary") == 0);
  b->free = mcb_now();
  mcb_advert_within(b, 30000, true);
  assert_true(mcb_quiet(b, 120000));

  /* Its floods name repeaters by two bytes */

  mcb_text(b, 1, g_people[A].id, "By the old one");
  SENT(b, &out);
  assert_int_equal(out.frame.pathlen, mc_packet_pathlen(0, 2));
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));

  b->hold_keys = true;
  mcb_make_keys(b, 2);
  UNTIL(b, b->keys_held);
  mcb_text(b, 3, g_people[C].id, "Too late");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 2, 3, RESULT(SENT), 0) && !b->mc.sending);
  assert_int_equal(pnut_mesh_provider_keys_reply(&b->layer, &b->keys,
                                                 PNUT_STATUS_OK, NULL), 0);
  UNTIL(b, mcb_reported(b, 3, 2, RESULT(DONE), 0) && mcb_idle(b));
  assert_true(mc_node_key(b->own.id, pub));
  assert_memory_not_equal(pub, g_people[B].pub, sizeof(pub));

  mcb_text(b, 4, g_people[A].id, "By the new one");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 4, 4, RESULT(SENT), 0) && mcb_idle(b));
  assert_int_equal(mc_packet_sealed_read(&out.frame, &s), 0);
  assert_int_equal(mc_crypt_shared(g_people[A].secret, pub, secret), 0);
  assert_true(mc_crypt_open(secret, s.sealed, s.len, plain,
                            sizeof(plain)) > 0);
  mcb_give_up(b, 4);

  for (; !mcb_sent(b, &p); mcb_pass(b, 4))
    {
      mcb_skip(b, 1000);
    }

  mcb_reads_advert(b, &p, pub, true);
  assert_true(mcb_quiet(b, 120000));
  assert_int_equal(b->nreports, 4);
}

/****************************************************************************
 * Name: test_announce_order
 *
 * Description:
 *   By hand: refused without a clock; both kinds at once, each with its own
 *   second; one more of a kind that is still under way is not taken; and
 *   what Radio says is passed on.
 *
 ****************************************************************************/

static void test_announce_order(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  uint32_t times[2];
  bool near;
  int i;

  b->values.advert_hours = 0;
  mcb_begin(b);
  mcb_advertise(b, 1, true);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(FAILED), REASON(NO_CLOCK)));
  mcb_clock(b, true);
  mcb_advert_within(b, 30000, true);

  mcb_advertise(b, 2, true);
  mcb_advertise(b, 3, false);
  mcb_advertise(b, 4, false);
  UNTIL(b, mcb_reported(b, 2, 4, RESULT(FAILED), REASON(CHANNEL_BUSY)));
  for (i = 0; i < 2; i++)
    {
      SENT(b, &out);
      near     = out.frame.way == MC_PACKET_DIRECT;
      times[i] = mcb_reads_advert(b, &out, g_people[B].pub, near);
      UNTIL(b, mcb_reported(b, 3 + i, near ? 2 : 3, RESULT(DONE), 0));
    }

  assert_int_not_equal(times[0], times[1]);
  UNTIL(b, b->advert_last == b->mc.advert_last);
  assert_true(b->advert_mesh != 0);

  UNTIL(b, mcb_idle(b));
  mcb_airplane(b, true);
  mcb_advertise(b, 5, false);
  UNTIL(b, mcb_reported(b, 5, 5, RESULT(FAILED), REASON(NOT_ALLOWED)));
}

/****************************************************************************
 * Name: test_announce_spare
 *
 * Description:
 *   With half of the hour's air used, the ones that go by themselves wait,
 *   for as long as Radio says; one by hand goes, and so does a text.  In
 *   airplane mode they wait for its end.
 *
 ****************************************************************************/

static void test_announce_spare(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  uint32_t minute;
  int band;

  b->values.advert_hours = 0;
  mcb_begin(b);
  UNTIL(b, b->radio.plan != NULL);
  band   = radio_band_of(b->radio.plan, b->radio.lora.freq_hz,
                         b->radio.lora.bw_hz);
  minute = mcb_now() / 60000;
  radio_air_add(&b->radio.air[band], minute,
                radio_air_budget(&b->radio.plan->bands[band], true));
  mcb_clock(b, true);
  assert_true(mcb_quiet(b, 40000));
  mcb_advertise(b, 1, true);
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(DONE), 0) && mcb_idle(b));
  mcb_text(b, 2, g_channels[0].told.id, "By hand as well");
  SENT(b, &out);
  UNTIL(b, mcb_idle(b));
  assert_true(mcb_quiet(b, 50 * 60000));

  /* Its time comes while the phone is on a plane */

  mcb_airplane(b, true);
  assert_true(mcb_quiet(b, 20 * 60000));
  mcb_airplane(b, false);
  mcb_advert_within(b, 3000, true);
  assert_true(mcb_quiet(b, 2 * HOUR_MS));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    MCB_TEST(test_announce_start),
    MCB_TEST(test_announce_when),
    MCB_TEST(test_announce_mesh),
    MCB_TEST(test_announce_again),
    MCB_TEST(test_announce_order),
    MCB_TEST(test_announce_spare),
  };

  mcb_people();
  return cmocka_run_group_tests(tests, NULL, NULL);
}
