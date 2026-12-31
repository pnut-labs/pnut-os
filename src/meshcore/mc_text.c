/****************************************************************************
 * pnut-os/src/meshcore/mc_text.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The inside of MeshCore's texts (mc_text.h):
 *
 *   [time 4, little endian] [kind << 2 | try's low 2 bits] [text]
 *
 * then, for a try from 4 on, a zero and the try's number; then zeros to a
 * whole block.  A text that fills its last block has no zero after it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <pnut/crypto.h>

#include "mc_packet.h"
#include "mc_text.h"
#include "mc_utf8.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TEXT_AT_KIND       4
#define TEXT_KIND_PLAIN    0       /* The one kind we take and send */
#define TEXT_TAIL          4       /* The first try with its number after
                                    * the text, and the last there is */
#define TEXT_ATTEMPT_MAX   254

#define TEXT_REPLACEMENT   "\xef\xbf\xbd"    /* U+FFFD */

#define TEXT_CHANNEL_ID    "ch:"   /* What a channel's id begins with */
#define TEXT_CHANNEL_LEN   (sizeof(TEXT_CHANNEL_ID) - 1)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: text_read
 *
 * Description:
 *   What both kinds have: the time, and the text up to its first zero.
 *
 ****************************************************************************/

static int text_read(FAR const uint8_t *plain, size_t len,
                     FAR struct mc_text_s *text)
{
  if (len < MC_TEXT_HEAD || len > MC_PACKET_PLAIN)
    {
      return -EBADMSG;
    }

  if (plain[TEXT_AT_KIND] >> 2 != TEXT_KIND_PLAIN)
    {
      return -ENOTSUP;
    }

  memset(text, 0, sizeof(*text));
  text->time    = (uint32_t)plain[0] | (uint32_t)plain[1] << 8 |
                  (uint32_t)plain[2] << 16 | (uint32_t)plain[3] << 24;
  text->text    = &plain[MC_TEXT_HEAD];
  text->len     = (uint8_t)strnlen((FAR const char *)text->text,
                                   len - MC_TEXT_HEAD);
  text->body    = text->text;
  text->bodylen = text->len;
  return OK;
}

/* A text's time and kind, which stand before it */

static void text_put_head(uint32_t time, uint8_t attempt,
                          FAR uint8_t *plain)
{
  plain[0]            = (uint8_t)time;
  plain[1]            = (uint8_t)(time >> 8);
  plain[2]            = (uint8_t)(time >> 16);
  plain[3]            = (uint8_t)(time >> 24);
  plain[TEXT_AT_KIND] = TEXT_KIND_PLAIN << 2 | (attempt & 3);
}

/****************************************************************************
 * Name: text_char
 *
 * Description:
 *   The bytes of the character these start with; 0 when they start with
 *   none that may be shown.
 *
 ****************************************************************************/

static size_t text_char(FAR const uint8_t *in, size_t len, bool lines)
{
  size_t size;

  if (in[0] < 0x80)
    {
      return (in[0] >= 0x20 && in[0] != 0x7f) ||
             (lines && (in[0] == '\t' || in[0] == '\n' || in[0] == '\r'));
    }

  size = in[0] < 0xe0 ? 2 : in[0] < 0xf0 ? 3 : 4;
  if (size > len || mc_utf8_prefix((FAR const char *)in, size) != size)
    {
      return 0;
    }

  /* U+0080 to U+009F are control characters too */

  return in[0] == 0xc2 && in[1] < 0xa0 ? 0 : size;
}

/****************************************************************************
 * Name: text_key
 *
 * Description:
 *   A key against duplicates, after who: the text's time, and its hash.
 *
 ****************************************************************************/

static void text_key(char kind, FAR const char *who,
                     FAR const struct mc_text_s *text, FAR char *key)
{
  uint8_t hash[PNUT_SHA256_BYTES];

  pnut_sha256(text->text, text->len, hash);
  snprintf(key, MC_TEXT_KEY,
           "%c:%.16s:%08" PRIx32 ":%02x%02x%02x%02x%02x%02x%02x%02x",
           kind, who, text->time, hash[0], hash[1], hash[2], hash[3],
           hash[4], hash[5], hash[6], hash[7]);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_text_node_read
 ****************************************************************************/

int mc_text_node_read(FAR const uint8_t *plain, size_t len,
                      FAR struct mc_text_s *text)
{
  size_t tail;
  int ret;

  ret = text_read(plain, len, text);
  if (ret < 0)
    {
      return ret;
    }

  if (!mc_utf8_text(text->text, len - MC_TEXT_HEAD))
    {
      return -EBADMSG;
    }

  /* The check lets nothing but a try's number stand after the zero */

  tail          = MC_TEXT_HEAD + text->len + 1;
  text->attempt = tail < len && plain[tail] != 0 ? plain[tail] :
                                                   plain[TEXT_AT_KIND] & 3;
  return OK;
}

/****************************************************************************
 * Name: mc_text_channel_read
 ****************************************************************************/

int mc_text_channel_read(FAR const uint8_t *plain, size_t len,
                         FAR struct mc_text_s *text)
{
  size_t i;
  int ret;

  ret = text_read(plain, len, text);
  if (ret < 0)
    {
      return ret;
    }

  for (i = 0; i + 1 < text->len; i++)
    {
      if (text->text[i] == ':' && text->text[i + 1] == ' ')
        {
          if (i > 0 && i <= MC_TEXT_NAME)
            {
              text->namelen  = (uint8_t)i;
              text->body    += i + 2;
              text->bodylen -= i + 2;
            }

          break;
        }
    }

  return OK;
}

/****************************************************************************
 * Name: mc_text_node_write
 ****************************************************************************/

int mc_text_node_write(uint32_t time, uint8_t attempt, FAR const char *text,
                       FAR uint8_t *plain, size_t size)
{
  size_t len  = strlen(text);
  size_t tail = attempt < TEXT_TAIL ? 0 : 2;

  if (attempt > TEXT_ATTEMPT_MAX || len + tail > MC_TEXT_MAX ||
      !mc_utf8_text((FAR const uint8_t *)text, len))
    {
      return -EINVAL;
    }

  if (size < MC_TEXT_HEAD + len + tail)
    {
      return -E2BIG;
    }

  text_put_head(time, attempt, plain);
  memcpy(&plain[MC_TEXT_HEAD], text, len);
  if (tail > 0)
    {
      plain[MC_TEXT_HEAD + len]     = 0;
      plain[MC_TEXT_HEAD + len + 1] = attempt;
    }

  return (int)(MC_TEXT_HEAD + len + tail);
}

/****************************************************************************
 * Name: mc_text_channel_write
 ****************************************************************************/

int mc_text_channel_write(uint32_t time, FAR const char *name,
                          FAR const char *text, FAR uint8_t *plain,
                          size_t size)
{
  size_t namelen = strlen(name);
  size_t len     = strlen(text);
  FAR uint8_t *p = &plain[MC_TEXT_HEAD];

  /* Checked apart is checked together: a character cut short at the end of
   * the name is refused either way
   */

  if (namelen + 2 + len > MC_TEXT_MAX ||
      !mc_utf8_text((FAR const uint8_t *)name, namelen) ||
      !mc_utf8_text((FAR const uint8_t *)text, len))
    {
      return -EINVAL;
    }

  if (size < MC_TEXT_HEAD + namelen + 2 + len)
    {
      return -E2BIG;
    }

  text_put_head(time, 0, plain);
  memcpy(p, name, namelen);
  memcpy(p + namelen, ": ", 2);
  memcpy(p + namelen + 2, text, len);
  return (int)(MC_TEXT_HEAD + namelen + 2 + len);
}

/****************************************************************************
 * Name: mc_text_clean
 ****************************************************************************/

size_t mc_text_clean(FAR const uint8_t *in, size_t len, bool lines,
                     FAR char *out, size_t size)
{
  FAR const char *from;
  size_t n = 0;
  size_t i = 0;
  size_t took;
  size_t put;

  while (i < len)
    {
      took = text_char(&in[i], len - i, lines);
      put  = took;
      from = (FAR const char *)&in[i];

      if (took == 0)
        {
          from = TEXT_REPLACEMENT;
          put  = sizeof(TEXT_REPLACEMENT) - 1;
          while (i + took < len &&
                 text_char(&in[i + took], len - i - took, lines) == 0)
            {
              took++;
            }
        }
      else if (in[i] == '\r')
        {
          from = "\n";
          took = i + 1 < len && in[i + 1] == '\n' ? 2 : 1;
        }

      if (n + put >= size)
        {
          break;
        }

      memcpy(&out[n], from, put);
      n += put;
      i += took;
    }

  out[n] = '\0';
  return n;
}

/****************************************************************************
 * Name: mc_text_node_key, mc_text_channel_key
 ****************************************************************************/

void mc_text_node_key(FAR const uint8_t *sender,
                      FAR const struct mc_text_s *text, FAR char *key)
{
  char who[17];

  snprintf(who, sizeof(who), "%02x%02x%02x%02x%02x%02x%02x%02x", sender[0],
           sender[1], sender[2], sender[3], sender[4], sender[5], sender[6],
           sender[7]);
  text_key('d', who, text, key);
}

void mc_text_channel_key(FAR const char *channel,
                         FAR const struct mc_text_s *text, FAR char *key)
{
  size_t skip = strncmp(channel, TEXT_CHANNEL_ID, TEXT_CHANNEL_LEN) == 0 ?
                TEXT_CHANNEL_LEN : 0;

  text_key('c', channel + skip, text, key);
}
