/****************************************************************************
 * pnut-os/src/radios/sim_air.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The air of the simulated LoRa radio (sim_radio.c): what its file says,
 * line by line, and what becomes of a packet at a radio.  The file is
 * text, and lines are only added:
 *
 *   on
 *     A radio joined: the first is number 1, the next 2.
 *
 *   packet at=<ms> from=<radio> n=<count> hz=<Hz> bw=<Hz> sf=<5-12>
 *          cr=<5-8> sync=<byte> pre=<symbols> dbm=<dBm> crc=<0|1>
 *          iq=<0|1> data=<hex>
 *     A packet, on one line: when it began (ms since 1970, the
 *     computer's; it may be still to come), who sent it (0: the tool,
 *     tools/lora-air.py), its sender's count, its configuration.  It lasts
 *     as long as on the air.
 *
 *   rule [from=<radio>] [to=<radio>] [path=<dB>] [noise=<dB>]
 *        [lose=<percent>] [damage=<percent>] [seed=<number>]
 *     What the way from a radio to another is like, both any when not
 *     named, for the packets after it in the file, until a later rule says
 *     otherwise.  A packet before it is not touched, however late a radio
 *     reads them.
 *
 * Nothing here draws a random number: which packets are lost or damaged
 * follows from the seed, the packet's sender and count, and the receiver,
 * so that a test sees the same each time.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sim_air.h"

/* The device's build has no use for it, and must not have it */

#if defined(__NuttX__) && !defined(CONFIG_ARCH_SIM)
#  error "The simulated LoRa radio is the simulator's alone"
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The way between two radios without a rule, a guess at some hundred metres
 * of houses: 14 dBm arrive as -96 dBm
 */

#define AIR_PATH_DB      110

/* A radio finds a packet while this many symbols of its preamble are left
 * (a guess at the chip's)
 */

#define AIR_FIND         5

/* The copies' clocks agree to some ms: a packet that begins this soon, in
 * ms, is on the air
 */

#define AIR_SOON         20

/* A packet's SNR as the chip tells it: quarters of a dB, a signed byte */

#define AIR_SNR_STEP     25
#define AIR_SNR_MAX      3175

/* A value without which a line says nothing */

#define AIR_NEEDED       INT64_MIN

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct air_key_s
{
  FAR const char *name;
  int64_t min;
  int64_t max;
  int64_t value;                  /* When the line does not name it */
};

struct air_noise_s
{
  uint32_t bw_hz;
  int16_t cdbm;                   /* Hundredths of a dBm */
};

/* What a throw is for, so that each has its own */

enum air_throw_e
{
  AIR_THROW_LOSE = 1,
  AIR_THROW_DAMAGE,
  AIR_THROW_BIT
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* A packet's words; the configuration's as the radio command's defaults */

enum packet_key_e
{
  PACKET_AT = 0,
  PACKET_FROM,
  PACKET_N,
  PACKET_HZ,
  PACKET_BW,
  PACKET_SF,
  PACKET_CR,
  PACKET_SYNC,
  PACKET_PRE,
  PACKET_DBM,
  PACKET_CRC,
  PACKET_IQ,
  PACKET_KEYS
};

static const struct air_key_s g_packet_keys[PACKET_KEYS] =
{
  { "at", 0, INT64_MAX, AIR_NEEDED },
  { "from", 0, SIM_AIR_ANY - 1, 0 },
  { "n", 0, UINT32_MAX, 0 },
  { "hz", 1, UINT32_MAX, AIR_NEEDED },
  { "bw", 1, UINT32_MAX, AIR_NEEDED },
  { "sf", 5, 12, AIR_NEEDED },
  { "cr", 5, 8, 5 },
  { "sync", 0, 0xff, 0x12 },
  { "pre", 6, UINT16_MAX, 16 },
  { "dbm", -40, 40, 14 },
  { "crc", 0, 1, 1 },
  { "iq", 0, 1, 0 }
};

/* A rule's words: enum sim_air_rule_e's first */

enum rule_key_e
{
  RULE_FROM = SIM_RULE_COUNT,
  RULE_TO,
  RULE_SEED,
  RULE_KEYS
};

static const struct air_key_s g_rule_keys[RULE_KEYS] =
{
  { "path", 0, 300, AIR_NEEDED },
  { "noise", 0, 100, AIR_NEEDED },
  { "lose", 0, 100, AIR_NEEDED },
  { "damage", 0, 100, AIR_NEEDED },
  { "from", 0, SIM_AIR_ANY - 1, SIM_AIR_ANY },
  { "to", 1, SIM_AIR_ANY - 1, SIM_AIR_ANY },
  { "seed", 0, INT64_MAX, AIR_NEEDED }
};

/* A receiver's own noise in each bandwidth: -174 dBm in each Hz, and 6 dB
 * of the receiver's
 */

static const struct air_noise_s g_noise[] =
{
  { 7812, -12907 },
  { 10416, -12782 },
  { 15625, -12606 },
  { 20833, -12481 },
  { 31250, -12305 },
  { 41666, -12180 },
  { 62500, -12004 },
  { 125000, -11703 },
  { 250000, -11402 },
  { 500000, -11101 }
};

/* What the way is like where no rule says it */

static const int32_t g_unruled[SIM_RULE_COUNT] =
{
  AIR_PATH_DB, 0, 0, 0
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: air_words
 *
 * Description:
 *   The words of a line, each <name>=<number>, into their values; a word
 *   named data is left as it is, in *data.
 *
 ****************************************************************************/

static int air_words(FAR char *words, FAR const struct air_key_s *keys,
                     int nkeys, FAR int64_t *values, FAR char **data)
{
  FAR char *save;
  FAR char *word;
  FAR char *text;
  FAR char *end;
  int i;

  for (i = 0; i < nkeys; i++)
    {
      values[i] = keys[i].value;
    }

  for (word = strtok_r(words, " ", &save); word != NULL;
       word = strtok_r(NULL, " ", &save))
    {
      text = strchr(word, '=');
      if (text == NULL)
        {
          return -EINVAL;
        }

      *text++ = '\0';
      if (data != NULL && strcmp(word, "data") == 0)
        {
          *data = text;
          continue;
        }

      for (i = 0; i < nkeys && strcmp(word, keys[i].name) != 0; i++);
      if (i == nkeys)
        {
          return -EINVAL;
        }

      errno = 0;
      values[i] = strtoll(text, &end, 0);
      if (end == text || *end != '\0' || errno != 0 ||
          values[i] < keys[i].min || values[i] > keys[i].max)
        {
          return -EINVAL;
        }
    }

  return OK;
}

static int air_digit(char c)
{
  return c >= '0' && c <= '9' ? c - '0' :
         c >= 'a' && c <= 'f' ? c - 'a' + 10 :
         c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* What the rules so far set for the way from a radio to another */

static int32_t air_ruled(FAR const struct sim_air_s *air, int what,
                         uint32_t from, uint32_t to)
{
  FAR const struct sim_air_rule_s *rule;
  unsigned int i;

  for (i = air->nrules; i > 0; i--)
    {
      rule = &air->rules[i - 1];
      if (rule->what == what &&
          (rule->from == SIM_AIR_ANY || rule->from == from) &&
          (rule->to == SIM_AIR_ANY || rule->to == to))
        {
          return rule->value;
        }
    }

  return g_unruled[what];
}

/****************************************************************************
 * Name: air_throw
 *
 * Description:
 *   A throw of the dice for a packet at a radio, the same each time: the
 *   seed and the rest mixed as splitmix64 mixes its state.
 *
 ****************************************************************************/

static uint32_t air_throw(FAR const struct sim_air_packet_s *p, uint32_t to,
                          int what)
{
  const uint64_t words[] =
  {
    p->from, p->count, to, (uint64_t)what
  };

  uint64_t h = p->seed;
  size_t i;

  for (i = 0; i < sizeof(words) / sizeof(words[0]); i++)
    {
      h  = (h ^ words[i]) + UINT64_C(0x9e3779b97f4a7c15);
      h  = (h ^ (h >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
      h  = (h ^ (h >> 27)) * UINT64_C(0x94d049bb133111eb);
      h ^= h >> 31;
    }

  return (uint32_t)(h >> 32);
}

/****************************************************************************
 * Name: air_signal
 *
 * Description:
 *   A packet's signal at a radio, in hundredths: what arrives of its
 *   power, and how far that is over the noise.
 *
 * Returned Value:
 *   Whether the radio can make it out: down to 7.5 dB below the noise at
 *   SF7, and 2.5 dB further for each spreading factor above (the SX1261/2
 *   datasheet's table 6-1).
 *
 ****************************************************************************/

static bool air_signal(FAR const struct sim_air_packet_s *p,
                       FAR int32_t *rssi_cdbm, FAR int32_t *snr_cdb)
{
  int32_t noise = 0;
  size_t i;

  for (i = 0; i < sizeof(g_noise) / sizeof(g_noise[0]); i++)
    {
      if (g_noise[i].bw_hz == p->lora.bw_hz)
        {
          noise = g_noise[i].cdbm;
        }
    }

  noise     += 100 * p->ruled[SIM_RULE_NOISE];
  *rssi_cdbm = 100 * (p->lora.power_dbm - p->ruled[SIM_RULE_PATH]);
  *snr_cdb   = *rssi_cdbm - noise;
  return *snr_cdb >= 1000 - 250 * p->lora.sf;
}

/****************************************************************************
 * Name: air_reaches
 *
 * Description:
 *   Whether a packet is one a radio's receiver takes for LoRa on its
 *   channel: the spreading factor and the bandwidth its own, the channels
 *   overlapping, the signal strong enough.  Another spreading factor on
 *   the same channel disturbs it little, and here not at all.
 *
 ****************************************************************************/

static bool air_reaches(FAR const struct sim_air_packet_s *p,
                        FAR const struct sim_air_ear_s *ear)
{
  int64_t apart = (int64_t)p->lora.freq_hz - ear->lora.freq_hz;
  int32_t rssi;
  int32_t snr;

  return p->lora.sf == ear->lora.sf && p->lora.bw_hz == ear->lora.bw_hz &&
         llabs(apart) < ear->lora.bw_hz && air_signal(p, &rssi, &snr);
}

/* Whether a packet is of a radio's own configuration: the chip follows a
 * sender up to a quarter of the bandwidth off, and reads the coding rate
 * from the packet's header
 */

static bool air_fits(FAR const struct radio_lora_s *a,
                     FAR const struct radio_lora_s *b)
{
  int64_t apart = (int64_t)a->freq_hz - b->freq_hz;

  return a->sf == b->sf && a->bw_hz == b->bw_hz && a->sync == b->sync &&
         a->invert_iq == b->invert_iq &&
         4 * llabs(apart) <= b->bw_hz;
}

/* Whether two packets are on the air at the same time */

static bool air_meet(FAR const struct sim_air_packet_s *a,
                     FAR const struct sim_air_packet_s *b)
{
  return a->start_ms < b->end_ms && b->start_ms < a->end_ms;
}

/* Whether a packet's fate at a radio is still to come */

static bool air_waits(FAR const struct sim_air_packet_s *p,
                      FAR const struct sim_air_ear_s *ear)
{
  return !p->done && p->end_ms > ear->since_ms;
}

/****************************************************************************
 * Name: air_place
 *
 * Description:
 *   Where to keep one more packet at a radio: in the place of the one that
 *   ended first, among those whose fate is known.  One that was on the air
 *   with a packet the radio may still hear, and is in its way, stays.
 *
 * Returned Value:
 *   The place, or NULL when none is free.
 *
 ****************************************************************************/

static FAR struct sim_air_packet_s *
air_place(FAR struct sim_air_s *air, FAR const struct sim_air_ear_s *ear)
{
  FAR struct sim_air_packet_s *place = NULL;
  FAR struct sim_air_packet_s *p;
  FAR struct sim_air_packet_s *other;
  bool stays;
  int i;
  int j;

  for (i = 0; i < SIM_AIR_PACKETS; i++)
    {
      p     = &air->packets[i];
      stays = air_waits(p, ear);
      if (!stays && (p->from == ear->number || air_reaches(p, ear)))
        {
          for (j = 0; j < SIM_AIR_PACKETS && !stays; j++)
            {
              other = &air->packets[j];
              stays = air_waits(other, ear) && air_meet(p, other) &&
                      air_fits(&other->lora, &ear->lora);
            }
        }

      if (!stays && (place == NULL || p->end_ms < place->end_ms))
        {
          place = p;
        }
    }

  return place;
}

/****************************************************************************
 * Name: air_packet, air_rule
 *
 * Description:
 *   A line's words, those after its first, as a packet or as rules.
 *
 ****************************************************************************/

static int air_packet(FAR struct sim_air_s *air,
                      FAR const struct sim_air_ear_s *ear, FAR char *words)
{
  FAR struct sim_air_packet_s *place;
  struct sim_air_packet_s p;
  int64_t v[PACKET_KEYS];
  FAR char *data = NULL;
  size_t len;
  size_t i;
  int what;
  int high;
  int low;

  if (air_words(words, g_packet_keys, PACKET_KEYS, v, &data) < 0 ||
      v[PACKET_AT] == AIR_NEEDED || v[PACKET_HZ] == AIR_NEEDED ||
      v[PACKET_BW] == AIR_NEEDED || v[PACKET_SF] == AIR_NEEDED ||
      data == NULL)
    {
      return -EINVAL;
    }

  len = strlen(data);
  if (len == 0 || len % 2 != 0 || len / 2 > RADIO_PAYLOAD)
    {
      return -EINVAL;
    }

  memset(&p, 0, sizeof(p));
  p.len = (uint8_t)(len / 2);
  for (i = 0; i < p.len; i++)
    {
      high = air_digit(data[2 * i]);
      low  = air_digit(data[2 * i + 1]);
      if (high < 0 || low < 0)
        {
          return -EINVAL;
        }

      p.data[i] = (uint8_t)(high << 4 | low);
    }

  if (!radio_bandwidth((uint32_t)v[PACKET_BW], &p.lora.bw_hz,
                       &p.lora.bw_code))
    {
      return -EINVAL;
    }

  p.from           = (uint32_t)v[PACKET_FROM];
  p.count          = (uint32_t)v[PACKET_N];
  p.lora.freq_hz   = (uint32_t)v[PACKET_HZ];
  p.lora.sf        = (uint8_t)v[PACKET_SF];
  p.lora.cr        = (uint8_t)v[PACKET_CR];
  p.lora.sync      = (uint8_t)v[PACKET_SYNC];
  p.lora.preamble  = (uint16_t)v[PACKET_PRE];
  p.lora.power_dbm = (int8_t)v[PACKET_DBM];
  p.lora.crc       = v[PACKET_CRC] != 0;
  p.lora.invert_iq = v[PACKET_IQ] != 0;
  p.lora.ldro      = radio_ldro(p.lora.sf, p.lora.bw_hz);
  p.start_ms       = (uint64_t)v[PACKET_AT];
  p.end_ms         = p.start_ms +
                     radio_air_ms(radio_airtime_us(&p.lora, p.len));

  p.seed           = air->seed;
  for (what = 0; what < SIM_RULE_COUNT; what++)
    {
      p.ruled[what] = air_ruled(air, what, p.from, ear->number);
    }

  place = air_place(air, ear);
  if (place == NULL)
    {
      return -ENOSPC;
    }

  *place = p;
  return SIM_AIR_PACKET;
}

static int air_rule(FAR struct sim_air_s *air, FAR char *words)
{
  int64_t v[RULE_KEYS];
  struct sim_air_rule_s rule;
  unsigned int kept;
  unsigned int i;
  int what;

  if (air_words(words, g_rule_keys, RULE_KEYS, v, NULL) < 0)
    {
      return -EINVAL;
    }

  if (v[RULE_SEED] != AIR_NEEDED)
    {
      air->seed = (uint64_t)v[RULE_SEED];
    }

  for (what = 0; what < SIM_RULE_COUNT; what++)
    {
      if (v[what] == AIR_NEEDED)
        {
          continue;
        }

      rule.what  = (uint8_t)what;
      rule.from  = (uint32_t)v[RULE_FROM];
      rule.to    = (uint32_t)v[RULE_TO];
      rule.value = (int32_t)v[what];

      /* The same way's rule before it goes */

      for (i = 0, kept = 0; i < air->nrules; i++)
        {
          if (air->rules[i].what != rule.what ||
              air->rules[i].from != rule.from ||
              air->rules[i].to != rule.to)
            {
              air->rules[kept++] = air->rules[i];
            }
        }

      air->nrules = kept;
      if (air->nrules == SIM_AIR_RULES)
        {
          return -ENOSPC;
        }

      air->rules[air->nrules++] = rule;
    }

  return SIM_AIR_RULE;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void sim_air_init(FAR struct sim_air_s *air)
{
  memset(air, 0, sizeof(*air));
}

int sim_air_line(FAR struct sim_air_s *air,
                 FAR const struct sim_air_ear_s *ear, FAR char *line)
{
  FAR char *words = line + strcspn(line, " ");

  if (*line == '\0' || *line == '#')
    {
      return SIM_AIR_BLANK;
    }

  if (*words != '\0')
    {
      *words++ = '\0';
    }

  if (strcmp(line, "on") == 0)
    {
      air->radios++;
      return SIM_AIR_ON;
    }

  return strcmp(line, "packet") == 0 ? air_packet(air, ear, words) :
         strcmp(line, "rule") == 0 ? air_rule(air, words) : -EINVAL;
}

int sim_air_format(FAR const struct sim_air_packet_s *packet,
                   FAR char *line, size_t size)
{
  FAR const struct radio_lora_s *lora = &packet->lora;
  size_t used;
  size_t i;

  used = (size_t)snprintf(line, size, "packet at=%" PRIu64 " from=%" PRIu32
                          " n=%" PRIu32 " hz=%" PRIu32 " bw=%" PRIu32
                          " sf=%d cr=%d sync=0x%02x pre=%d dbm=%d crc=%d"
                          " iq=%d data=", packet->start_ms, packet->from,
                          packet->count, lora->freq_hz, lora->bw_hz,
                          lora->sf, lora->cr, lora->sync, lora->preamble,
                          lora->power_dbm, lora->crc, lora->invert_iq);
  if (used + 2 * (size_t)packet->len + 2 > size)
    {
      return -ENOSPC;
    }

  for (i = 0; i < packet->len; i++)
    {
      used += (size_t)snprintf(line + used, size - used, "%02x",
                               packet->data[i]);
    }

  line[used++] = '\n';
  line[used]   = '\0';
  return (int)used;
}

FAR struct sim_air_packet_s *sim_air_ended(FAR struct sim_air_s *air,
                                           uint64_t now_ms)
{
  FAR struct sim_air_packet_s *first = NULL;
  FAR struct sim_air_packet_s *p;
  int i;

  for (i = 0; i < SIM_AIR_PACKETS; i++)
    {
      p = &air->packets[i];
      if (p->len > 0 && !p->done && p->end_ms <= now_ms &&
          (first == NULL || p->end_ms < first->end_ms))
        {
          first = p;
        }
    }

  return first;
}

int sim_air_fate(FAR const struct sim_air_s *air,
                 FAR const struct sim_air_packet_s *packet,
                 FAR const struct sim_air_ear_s *ear,
                 FAR struct radio_heard_s *heard)
{
  FAR const struct sim_air_packet_s *other;
  uint32_t preamble = packet->lora.preamble;
  uint32_t bit;
  int32_t rssi;
  int32_t snr;
  bool collided = false;
  int i;

  if (!air_fits(&packet->lora, &ear->lora))
    {
      return SIM_FATE_OTHER;
    }

  if (packet->start_ms + (preamble - AIR_FIND) *
      ((uint64_t)1000 << packet->lora.sf) / packet->lora.bw_hz <
      ear->since_ms)
    {
      return SIM_FATE_LATE;
    }

  if (ear->gap_us > 0 && preamble * ((uint64_t)1000000 << packet->lora.sf) /
      packet->lora.bw_hz <= ear->gap_us)
    {
      return SIM_FATE_ASLEEP;
    }

  for (i = 0; i < SIM_AIR_PACKETS; i++)
    {
      other = &air->packets[i];
      if (other == packet || !air_meet(other, packet))
        {
          continue;
        }

      if (other->from == ear->number)
        {
          return SIM_FATE_SENDING;
        }

      collided = collided || air_reaches(other, ear);
    }

  if (!air_signal(packet, &rssi, &snr))
    {
      return SIM_FATE_WEAK;
    }

  if (collided)
    {
      return SIM_FATE_COLLIDED;
    }

  if (air_throw(packet, ear->number, AIR_THROW_LOSE) % 100 <
      (uint32_t)packet->ruled[SIM_RULE_LOSE])
    {
      return SIM_FATE_LOST;
    }

  memset(heard, 0, sizeof(*heard));
  heard->len = packet->len;
  memcpy(heard->data, packet->data, packet->len);
  heard->rssi_dbm = (int16_t)(rssi / 100);
  heard->snr_cdb  = (int16_t)(snr > AIR_SNR_MAX ? AIR_SNR_MAX :
                              snr / AIR_SNR_STEP * AIR_SNR_STEP);

  /* One bit wrong: its CRC tells, if it has one */

  if (air_throw(packet, ear->number, AIR_THROW_DAMAGE) % 100 <
      (uint32_t)packet->ruled[SIM_RULE_DAMAGE])
    {
      bit = air_throw(packet, ear->number, AIR_THROW_BIT) %
            (8 * (uint32_t)packet->len);
      heard->data[bit / 8] ^= (uint8_t)(1 << (bit % 8));
      heard->crc_error      = packet->lora.crc;
    }

  return SIM_FATE_HEARD;
}

bool sim_air_busy(FAR const struct sim_air_s *air,
                  FAR const struct sim_air_ear_s *ear, uint64_t now_ms)
{
  FAR const struct sim_air_packet_s *p;
  int i;

  for (i = 0; i < SIM_AIR_PACKETS; i++)
    {
      p = &air->packets[i];
      if (p->from != ear->number && p->start_ms <= now_ms + AIR_SOON &&
          now_ms < p->end_ms && air_reaches(p, ear))
        {
          return true;
        }
    }

  return false;
}
