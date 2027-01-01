/****************************************************************************
 * pnut-os/src/meshcore/mc_channel.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's channels (mc_channel.h).  A name, in a link above all, may
 * hold any bytes, and is a stranger's: one that is not valid UTF-8 or has a
 * control character, which the mesh layer would refuse, or that shows less
 * than is in it, is refused here (pnut/name.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <pnut/crypto.h>
#include <pnut/name.h>

#include "mc_channel.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A link, its beginning and the two parts of it that count */

#define CHANNEL_LINK      "meshcore://channel/add?"
#define CHANNEL_LINK_NAME "name="
#define CHANNEL_LINK_KEY  "secret="

/* The longest link the mesh's interface brings, with its NUL */

#define CHANNEL_LINK_MAX  sizeof(((FAR pnut_mesh_add_channel_request_t *)0) \
                                 ->link)

/* An id: this, then a hash's first bytes in digits */

#define CHANNEL_ID        "ch:"
#define CHANNEL_ID_BYTES  8

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The key of MeshCore's Public channel, which every MeshCore node has.  It
 * is published in MeshCore's docs/faq.md, 5.6, "What is the public key for
 * the default public channel?".  It is kept here alone, and never printed.
 */

static const uint8_t g_channel_public[MC_CHANNEL_KEY] =
{
  0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a,
  0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool channel_space(char ch)
{
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

/* A hexadecimal digit's value, or -1 for another character */

static int channel_digit(char ch)
{
  if (ch >= '0' && ch <= '9')
    {
      return ch - '0';
    }

  if (ch >= 'a' && ch <= 'f')
    {
      return ch - 'a' + 10;
    }

  return ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

/****************************************************************************
 * Name: channel_name
 *
 * Description:
 *   A channel's name, without the spaces around it, in out, which has room
 *   for size bytes; whether it is one.
 *
 ****************************************************************************/

static bool channel_name(FAR const char *text, FAR char *out, size_t size)
{
  size_t len;

  while (channel_space(*text))
    {
      text++;
    }

  len = strlen(text);
  while (len > 0 && channel_space(text[len - 1]))
    {
      len--;
    }

  if (len == 0 || len >= size)
    {
      return false;
    }

  memcpy(out, text, len);
  out[len] = '\0';
  return pnut_name_readable(out);
}

/****************************************************************************
 * Name: channel_key
 *
 * Description:
 *   A key from its digits, with spaces anywhere; whether it is one: a digit
 *   more or fewer, or anything else among them, and it is not.
 *
 ****************************************************************************/

static bool channel_key(FAR const char *text, FAR uint8_t *key)
{
  size_t digits = 0;
  int value;

  memset(key, 0, MC_CHANNEL_KEY);
  for (; *text != '\0'; text++)
    {
      if (channel_space(*text))
        {
          continue;
        }

      value = channel_digit(*text);
      if (value < 0 || digits == 2 * MC_CHANNEL_KEY)
        {
          return false;
        }

      key[digits / 2] = (uint8_t)(key[digits / 2] << 4 | value);
      digits++;
    }

  return digits == 2 * MC_CHANNEL_KEY;
}

/* The key a #name gives: the first bytes of its hash, the # and all */

static void channel_name_key(FAR const char *name, FAR uint8_t *key)
{
  uint8_t hash[PNUT_SHA256_BYTES];

  pnut_sha256(name, strlen(name), hash);
  memcpy(key, hash, MC_CHANNEL_KEY);
  pnut_wipe(hash, sizeof(hash));
}

/****************************************************************************
 * Name: channel_make
 *
 * Description:
 *   A channel from its key and its name: all the rest is made from them.
 *   They may be the channel's own: it is written last, whole.
 *
 ****************************************************************************/

static void channel_make(FAR struct mc_channel_s *channel,
                         FAR const char *name, FAR const uint8_t *key)
{
  struct mc_channel_s made;
  uint8_t named[MC_CHANNEL_KEY];
  uint8_t hash[PNUT_SHA256_BYTES];
  FAR char *id = made.told.id;
  size_t n;
  int i;

  memset(&made, 0, sizeof(made));
  memcpy(made.secret, key, MC_CHANNEL_KEY);

  pnut_sha256(key, MC_CHANNEL_KEY, hash);
  made.hash = hash[0];
  n = strlcpy(id, CHANNEL_ID, sizeof(made.told.id));
  for (i = 0; i < CHANNEL_ID_BYTES; i++)
    {
      n += snprintf(id + n, sizeof(made.told.id) - n, "%02x", hash[i]);
    }

  made.told.kind = PNUT_MESH_CHANNEL_KIND_PRIVATE;
  if (pnut_equal(key, g_channel_public, MC_CHANNEL_KEY))
    {
      name = "Public";
      made.told.kind = PNUT_MESH_CHANNEL_KIND_PUBLIC;
    }
  else if (name[0] == '#')
    {
      channel_name_key(name, named);
      if (pnut_equal(key, named, MC_CHANNEL_KEY))
        {
          made.told.kind = PNUT_MESH_CHANNEL_KIND_NAMED;
        }

      pnut_wipe(named, sizeof(named));
    }

  strlcpy(made.told.name, name, sizeof(made.told.name));
  memcpy(channel, &made, sizeof(made));
  pnut_wipe(&made, sizeof(made));
  pnut_wipe(hash, sizeof(hash));
}

/****************************************************************************
 * Name: channel_unescape
 *
 * Description:
 *   A link's part as it was before it was put in a link, in its own place:
 *   %XX is a byte, + a space.  False for half an escape, or one of a zero,
 *   which would end the text there.
 *
 ****************************************************************************/

static bool channel_unescape(FAR char *text)
{
  FAR char *out = text;
  int high;
  int low;

  for (; *text != '\0'; text++)
    {
      if (*text == '%')
        {
          high = channel_digit(text[1]);
          low  = high < 0 ? -1 : channel_digit(text[2]);
          if (low < 0 || (high | low) == 0)
            {
              return false;
            }

          *out++ = (char)(high << 4 | low);
          text += 2;
        }
      else
        {
          *out++ = *text == '+' ? ' ' : *text;
        }
    }

  *out = '\0';
  return true;
}

/****************************************************************************
 * Name: channel_part
 *
 * Description:
 *   Whether a part of a link is the one of that name; its value then.
 *   False for one that was there already: two people whose phones took a
 *   different one of the two would be in different channels.
 *
 ****************************************************************************/

static bool channel_part(FAR char *part, FAR const char *name,
                         FAR char **value)
{
  size_t len = strlen(name);

  if (strncasecmp(part, name, len) == 0)
    {
      if (*value != NULL)
        {
          return false;
        }

      *value = part + len;
    }

  return true;
}

/****************************************************************************
 * Name: channel_link
 *
 * Description:
 *   The name and the key in a link, each as it was typed into it.  They
 *   point into text, a copy of the link without tabs and new lines, which
 *   a link pasted from a message may have been broken with.
 *
 *   A link that has no key is no channel, a #name's neither, though the
 *   name would give it: the link was cut, and the name with it, perhaps.
 *
 ****************************************************************************/

static bool channel_link(FAR const char *link, FAR char *text, size_t size,
                         FAR char **name, FAR char **key)
{
  FAR char *part = text;
  FAR char *next;
  size_t len = 0;

  while (channel_space(*link))
    {
      link++;
    }

  for (; *link != '\0'; link++)
    {
      if (*link != ' ' && channel_space(*link))
        {
          continue;
        }

      if (len + 1 >= size)
        {
          return false;
        }

      text[len++] = *link;
    }

  text[len] = '\0';
  len = sizeof(CHANNEL_LINK) - 1;
  if (strncasecmp(text, CHANNEL_LINK, len) != 0)
    {
      return false;
    }

  for (part = text + len; part != NULL; part = next)
    {
      next = strchr(part, '&');
      if (next != NULL)
        {
          *next++ = '\0';
        }

      if (!channel_part(part, CHANNEL_LINK_NAME, name) ||
          !channel_part(part, CHANNEL_LINK_KEY, key))
        {
          return false;
        }
    }

  return *name != NULL && *key != NULL && channel_unescape(*name) &&
         channel_unescape(*key);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_channel_public
 ****************************************************************************/

void mc_channel_public(FAR struct mc_channel_s *channel)
{
  channel_make(channel, "", g_channel_public);
}

/****************************************************************************
 * Name: mc_channel_kept
 ****************************************************************************/

int mc_channel_kept(FAR struct mc_channel_s *channel, FAR const char *name,
                    FAR const uint8_t *key, size_t len)
{
  if (len != MC_CHANNEL_KEY)
    {
      return -EINVAL;
    }

  channel_make(channel, name, key);
  return OK;
}

/****************************************************************************
 * Name: mc_channel_given
 ****************************************************************************/

int mc_channel_given(FAR struct mc_channel_s *channel, FAR const char *name,
                     FAR const char *typed, FAR const char *link)
{
  char label[sizeof(channel->told.name)];
  char text[CHANNEL_LINK_MAX];
  uint8_t key[MC_CHANNEL_KEY];
  FAR char *link_name = NULL;
  FAR char *link_key = NULL;
  bool ok;

  text[0] = '\0';
  if (link[0] != '\0')
    {
      ok = name[0] == '\0' && typed[0] == '\0' &&
           channel_link(link, text, sizeof(text), &link_name, &link_key) &&
           channel_name(link_name, label, sizeof(label)) &&
           channel_key(link_key, key);
    }
  else if (typed[0] != '\0')
    {
      ok = channel_name(name, label, sizeof(label)) &&
           channel_key(typed, key);
    }
  else
    {
      /* What is after the # shows: no name ends with a space */

      ok = channel_name(name, label, sizeof(label)) &&
           label[0] == '#' && label[1] != '\0';
      if (ok)
        {
          channel_name_key(label, key);
        }
    }

  if (ok)
    {
      channel_make(channel, label, key);
    }
  else
    {
      memset(channel, 0, sizeof(*channel));
    }

  pnut_wipe(label, sizeof(label));
  pnut_wipe(text, sizeof(text));
  pnut_wipe(key, sizeof(key));
  return ok ? OK : -EINVAL;
}
