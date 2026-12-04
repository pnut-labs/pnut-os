/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_json.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A reader of an array of flat JSON objects, a byte at a time, for the
 * Radio Browser directory's answers (netradio_json.h)
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "netradio_json.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum json_state_e
{
  JSON_START = 0,                 /* Before the array's [ */
  JSON_ELEMENT,                   /* An element, or the array's ] */
  JSON_ELEMENT_NEXT,              /* After an element: , or ] */
  JSON_KEY,                       /* A key's ", or the object's } */
  JSON_KEY_STRING,                /* Inside a key */
  JSON_COLON,                     /* The : after a key */
  JSON_VALUE,                     /* A value */
  JSON_VALUE_STRING,              /* Inside a string value */
  JSON_VALUE_WORD,                /* A number, true, false or null */
  JSON_MEMBER_NEXT,               /* After a value: , or } */
  JSON_SKIP,                      /* Inside a value skipped */
  JSON_SKIP_WORD,                 /* An element skipped, not a string */
  JSON_DONE,
  JSON_ERROR
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool json_space(char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool json_word(char c)
{
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
         (c >= 'A' && c <= 'Z') || c == '-' || c == '+' || c == '.';
}

/* Append bytes to the key or the value, whole or not at all: once one
 * does not fit, it is cut, and nothing more is added
 */

static void json_put(FAR struct netradio_json_s *json,
                     FAR const char *bytes, size_t n)
{
  FAR char *buf;
  FAR uint16_t *len;
  FAR bool *cut;
  size_t size;

  if (json->state == JSON_KEY_STRING)
    {
      buf = json->key;
      len = &json->keylen;
      cut = &json->keycut;
      size = sizeof(json->key);
    }
  else
    {
      buf = json->value;
      len = &json->valuelen;
      cut = &json->valuecut;
      size = sizeof(json->value);
    }

  if (*cut || *len + n > size - 1)
    {
      *cut = true;
      return;
    }

  memcpy(buf + *len, bytes, n);
  *len += n;
  buf[*len] = '\0';
}

/* A character, U+0000 to U+10FFFF, as UTF-8; a control one as a space */

static void json_put_code(FAR struct netradio_json_s *json, uint32_t code)
{
  char utf8[4];

  if (code < 0x20 || code == 0x7f)
    {
      json_put(json, " ", 1);
    }
  else if (code < 0x80)
    {
      utf8[0] = (char)code;
      json_put(json, utf8, 1);
    }
  else if (code < 0x800)
    {
      utf8[0] = (char)(0xc0 | (code >> 6));
      utf8[1] = (char)(0x80 | (code & 0x3f));
      json_put(json, utf8, 2);
    }
  else if (code < 0x10000)
    {
      utf8[0] = (char)(0xe0 | (code >> 12));
      utf8[1] = (char)(0x80 | ((code >> 6) & 0x3f));
      utf8[2] = (char)(0x80 | (code & 0x3f));
      json_put(json, utf8, 3);
    }
  else
    {
      utf8[0] = (char)(0xf0 | (code >> 18));
      utf8[1] = (char)(0x80 | ((code >> 12) & 0x3f));
      utf8[2] = (char)(0x80 | ((code >> 6) & 0x3f));
      utf8[3] = (char)(0x80 | (code & 0x3f));
      json_put(json, utf8, 4);
    }
}

/* A high surrogate not followed by its low one: the replacement
 * character in its place
 */

static void json_lone_high(FAR struct netradio_json_s *json)
{
  if (json->high != 0)
    {
      json->high = 0;
      json_put_code(json, 0xfffd);
    }
}

/* A byte of a string as written: UTF-8 kept whole (a character's first
 * byte reserves room for all its bytes, so that a cut never splits one),
 * a byte out of place as '?'
 */

static void json_raw(FAR struct netradio_json_s *json, uint8_t c)
{
  uint8_t need;
  FAR bool *cut;
  FAR uint16_t *len;
  size_t size;

  json_lone_high(json);
  if (c < 0x80)
    {
      json->follow = 0;
      json_put_code(json, c);
      return;
    }

  if ((c & 0xc0) == 0x80)
    {
      if (json->follow > 0)
        {
          json->follow--;
          json_put(json, (FAR const char *)&c, 1);
        }
      else
        {
          json_put(json, "?", 1);
        }

      return;
    }

  need = c >= 0xf8 ? 0 : c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
  if (need == 0)
    {
      json->follow = 0;
      json_put(json, "?", 1);
      return;
    }

  if (json->state == JSON_KEY_STRING)
    {
      cut = &json->keycut;
      len = &json->keylen;
      size = sizeof(json->key);
    }
  else
    {
      cut = &json->valuecut;
      len = &json->valuelen;
      size = sizeof(json->value);
    }

  if (*len + need + 1 > size - 1)
    {
      *cut = true;
    }

  json->follow = need;
  json_put(json, (FAR const char *)&c, 1);
}

static int json_hex(char c)
{
  if (c >= '0' && c <= '9')
    {
      return c - '0';
    }

  if (c >= 'a' && c <= 'f')
    {
      return c - 'a' + 10;
    }

  if (c >= 'A' && c <= 'F')
    {
      return c - 'A' + 10;
    }

  return -1;
}

/* A \u escape's code unit, surrogates paired */

static void json_unit(FAR struct netradio_json_s *json)
{
  uint16_t unit = json->unit;

  if (unit >= 0xd800 && unit <= 0xdbff)
    {
      json_lone_high(json);
      json->high = unit;
      return;
    }

  if (unit >= 0xdc00 && unit <= 0xdfff)
    {
      if (json->high != 0)
        {
          json_put_code(json, 0x10000 +
                              (((uint32_t)json->high - 0xd800) << 10) +
                              (unit - 0xdc00));
          json->high = 0;
        }
      else
        {
          json_put_code(json, 0xfffd);
        }

      return;
    }

  json_lone_high(json);
  json_put_code(json, unit);
}

/* A byte inside a key or a string value: true at its closing quote */

static int json_string(FAR struct netradio_json_s *json, char c)
{
  int digit;

  if (json->hex > 0)
    {
      digit = json_hex(c);
      if (digit < 0)
        {
          return -EPROTO;
        }

      json->unit = (json->unit << 4) | digit;
      if (++json->hex == 5)
        {
          json->hex = 0;
          json_unit(json);
        }

      return 0;
    }

  if (json->escape)
    {
      json->escape = false;
      switch (c)
        {
          case 'u':
            json->hex = 1;
            json->unit = 0;
            return 0;

          case '"':
          case '\\':
          case '/':
            json_lone_high(json);
            json_put(json, &c, 1);
            return 0;

          case 'b':
          case 'f':
          case 'n':
          case 'r':
          case 't':
            json_lone_high(json);
            json_put(json, " ", 1);
            return 0;

          default:
            return -EPROTO;
        }
    }

  if (c == '\\')
    {
      json->escape = true;
      return 0;
    }

  if (c == '"')
    {
      json_lone_high(json);
      return 1;
    }

  json_raw(json, (uint8_t)c);
  return 0;
}

static void json_value_begin(FAR struct netradio_json_s *json)
{
  json->valuelen = 0;
  json->valuecut = false;
  json->value[0] = '\0';
  json->follow = 0;
  json->high = 0;
}

static void json_field(FAR struct netradio_json_s *json, bool string)
{
  json->field(json->arg, json->key, json->value, json->valuelen, string,
              json->keycut || json->valuecut);
}

/* A byte of a value skipped: an object or an array, nested, or a string
 * element; true at its end
 */

static bool json_skip(FAR struct netradio_json_s *json, char c)
{
  if (json->string)
    {
      if (json->escape)
        {
          json->escape = false;
        }
      else if (c == '\\')
        {
          json->escape = true;
        }
      else if (c == '"')
        {
          json->string = false;
          return json->depth == 0;
        }

      return false;
    }

  if (c == '"')
    {
      json->string = true;
    }
  else if (c == '{' || c == '[')
    {
      if (json->depth == UINT8_MAX)
        {
          json->state = JSON_ERROR;
          return false;
        }

      json->depth++;
    }
  else if (c == '}' || c == ']')
    {
      json->depth--;
      return json->depth == 0;
    }

  return false;
}

static void json_skip_begin(FAR struct netradio_json_s *json, char c,
                            uint8_t after)
{
  json->state = JSON_SKIP;
  json->after = after;
  json->depth = c == '"' ? 0 : 1;
  json->string = c == '"';
  json->escape = false;
}

/* One byte, in the state it comes in */

static void json_byte(FAR struct netradio_json_s *json, char c)
{
  int ret;

  switch (json->state)
    {
      case JSON_START:
        if (c == '[')
          {
            json->state = JSON_ELEMENT;
          }
        else if (!json_space(c) && (uint8_t)c != 0xef &&
                 (uint8_t)c != 0xbb && (uint8_t)c != 0xbf)
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_ELEMENT:
        if (c == '{')
          {
            json->state = JSON_KEY;
          }
        else if (c == ']')
          {
            json->state = JSON_DONE;
          }
        else if (c == '[' || c == '"')
          {
            json_skip_begin(json, c, JSON_ELEMENT_NEXT);
          }
        else if (json_word(c))
          {
            json->state = JSON_SKIP_WORD;
          }
        else if (!json_space(c))
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_SKIP_WORD:
        if (!json_word(c))
          {
            json->state = JSON_ELEMENT_NEXT;
            json_byte(json, c);
          }

        break;

      case JSON_ELEMENT_NEXT:
        if (c == ',')
          {
            json->state = JSON_ELEMENT;
          }
        else if (c == ']')
          {
            json->state = JSON_DONE;
          }
        else if (!json_space(c))
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_KEY:
        if (c == '"')
          {
            json->state = JSON_KEY_STRING;
            json->keylen = 0;
            json->keycut = false;
            json->key[0] = '\0';
            json->escape = false;
            json->hex = 0;
            json->follow = 0;
            json->high = 0;
          }
        else if (c == '}')
          {
            json->end(json->arg);
            json->state = JSON_ELEMENT_NEXT;
          }
        else if (!json_space(c) && c != ',')
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_KEY_STRING:
        ret = json_string(json, c);
        if (ret < 0)
          {
            json->state = JSON_ERROR;
          }
        else if (ret > 0)
          {
            json->state = JSON_COLON;
          }

        break;

      case JSON_COLON:
        if (c == ':')
          {
            json->state = JSON_VALUE;
          }
        else if (!json_space(c))
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_VALUE:
        if (c == '"')
          {
            json->state = JSON_VALUE_STRING;
            json_value_begin(json);
            json->escape = false;
            json->hex = 0;
          }
        else if (c == '{' || c == '[')
          {
            json_skip_begin(json, c, JSON_MEMBER_NEXT);
          }
        else if (json_word(c))
          {
            json->state = JSON_VALUE_WORD;
            json_value_begin(json);
            json_put(json, &c, 1);
          }
        else if (!json_space(c))
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_VALUE_STRING:
        ret = json_string(json, c);
        if (ret < 0)
          {
            json->state = JSON_ERROR;
          }
        else if (ret > 0)
          {
            json_field(json, true);
            json->state = JSON_MEMBER_NEXT;
          }

        break;

      case JSON_VALUE_WORD:
        if (json_word(c))
          {
            json_put(json, &c, 1);
          }
        else
          {
            json_field(json, false);
            json->state = JSON_MEMBER_NEXT;
            json_byte(json, c);
          }

        break;

      case JSON_MEMBER_NEXT:
        if (c == ',')
          {
            json->state = JSON_KEY;
          }
        else if (c == '}')
          {
            json->end(json->arg);
            json->state = JSON_ELEMENT_NEXT;
          }
        else if (!json_space(c))
          {
            json->state = JSON_ERROR;
          }

        break;

      case JSON_SKIP:
        if (json_skip(json, c))
          {
            json->state = json->after;
          }

        break;

      default:
        break;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void netradio_json_init(FAR struct netradio_json_s *json,
                        netradio_json_field_t field,
                        netradio_json_end_t end, FAR void *arg)
{
  memset(json, 0, sizeof(*json));
  json->field = field;
  json->end = end;
  json->arg = arg;
  json->state = JSON_START;
}

int netradio_json_feed(FAR struct netradio_json_s *json,
                       FAR const char *data, size_t len)
{
  size_t i;

  for (i = 0; i < len && json->state < JSON_DONE; i++)
    {
      json_byte(json, data[i]);
    }

  if (json->state == JSON_ERROR)
    {
      return -EPROTO;
    }

  return json->state == JSON_DONE ? 1 : 0;
}
