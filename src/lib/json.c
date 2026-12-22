/****************************************************************************
 * pnut-os/src/lib/json.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A reader of JSON a byte at a time, as a reply comes (pnut/json.h, RFC
 * 0023), grown from the Radio app's reader of an array of flat objects
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/json.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define JSON_REPLACEMENT  0xfffd    /* U+FFFD, for what cannot be read */

/* The reader counts both in a uint8_t */

#if PNUT_JSON_DEPTH > 255 || PNUT_JSON_SKIP > 255
#  error "PNUT_JSON_DEPTH and PNUT_JSON_SKIP are at most 255"
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum json_state_e
{
  JSON_START = 0,                 /* Before the top value: spaces, a BOM */
  JSON_BOM,                       /* Inside the BOM */
  JSON_VALUE,                     /* A value, after : or an array's , */
  JSON_FIRST,                     /* After [: a value, or ] */
  JSON_KEY_FIRST,                 /* After {: a key, or } */
  JSON_KEY,                       /* After an object's ,: a key */
  JSON_COLON,                     /* The : after a key */
  JSON_NEXT,                      /* After a member or an element */
  JSON_STRING,                    /* Inside a key or a string value */
  JSON_NUMBER,
  JSON_WORD,                      /* true, false or null */
  JSON_DONE,
  JSON_ERROR
};

/* A number's grammar (RFC 8259, 6), the state after each byte */

enum json_number_e
{
  NUM_MINUS = 0,                  /* "-": a digit next */
  NUM_ZERO,                       /* A leading 0: no digit next */
  NUM_INT,
  NUM_DOT,                        /* "." : a digit next */
  NUM_FRAC,
  NUM_E,                          /* "e": a sign or a digit next */
  NUM_SIGN,                       /* The exponent's sign: a digit next */
  NUM_EXP
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const char * const g_words[] =
{
  "true", "false", "null"
};

static const uint8_t g_word_types[] =
{
  PNUT_JSON_TRUE, PNUT_JSON_FALSE, PNUT_JSON_NULL
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool json_space(uint8_t c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool json_digit(uint8_t c)
{
  return c >= '0' && c <= '9';
}

static void json_fail(FAR struct pnut_json_s *json, int error)
{
  if (json->state != JSON_ERROR)
    {
      json->error = error;
      json->state = JSON_ERROR;
    }
}

/* Give the callback an event, but for what is passed over; false when it
 * stopped the reading
 */

static bool json_emit(FAR struct pnut_json_s *json,
                      enum pnut_json_event_e event)
{
  int ret;

  if (json->skip > 0)
    {
      return true;
    }

  ret = json->cb(json->arg, json, event);
  if (ret < 0)
    {
      json_fail(json, ret);
      return false;
    }

  return true;
}

/* A new value, but one passed over: its container's is kept */

static void json_clear(FAR struct pnut_json_s *json, uint8_t type)
{
  if (json->skip > 0)
    {
      return;
    }

  json->type = type;
  json->len = 0;
  json->cut = false;
  json->value[0] = '\0';
}

/* Whether the innermost object or array open is an array, passed over or
 * of the path
 */

static bool json_in_array(FAR const struct pnut_json_s *json)
{
  int i = json->skip - 1;

  return i < 0 ? json->path[json->depth - 1].array :
                 (json->arrays[i / 8] & (1 << (i % 8))) != 0;
}

/* A value has ended: the top one, or a member or an element */

static void json_ended(FAR struct pnut_json_s *json)
{
  json->state = json->depth == 0 ? JSON_DONE : JSON_NEXT;
}

/* Append bytes to the key or the value, whole or not at all: once they
 * do not fit, it is cut, and nothing more is added.  One passed over is
 * not kept.
 */

static void json_put(FAR struct pnut_json_s *json, FAR const char *bytes,
                     size_t n)
{
  FAR struct pnut_json_level_s *level;

  if (json->skip > 0)
    {
      return;
    }

  if (json->inkey)
    {
      level = &json->path[json->depth - 1];
      if (level->cut || level->keylen + n > PNUT_JSON_KEY_MAX - 1)
        {
          level->cut = true;
          return;
        }

      memcpy(level->key + level->keylen, bytes, n);
      level->keylen += n;
      level->key[level->keylen] = '\0';
      return;
    }

  if (json->cut || json->len + n > PNUT_JSON_VALUE_MAX - 1)
    {
      json->cut = true;
      return;
    }

  memcpy(json->value + json->len, bytes, n);
  json->len += n;
  json->value[json->len] = '\0';
}

/* A character, U+0001 to U+10FFFF, as UTF-8 */

static void json_put_code(FAR struct pnut_json_s *json, uint32_t code)
{
  char utf8[4];

  if (code < 0x80)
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

/* A high surrogate not followed by its low one: U+FFFD in its place */

static void json_lone_high(FAR struct pnut_json_s *json)
{
  if (json->high != 0)
    {
      json->high = 0;
      json_put_code(json, JSON_REPLACEMENT);
    }
}

/* A character of the string, other than a \u escape's */

static void json_char(FAR struct pnut_json_s *json, uint32_t code)
{
  json_lone_high(json);
  json_put_code(json, code);
}

/* A character's last UTF-8 byte read: kept if it was written in as few
 * bytes as it takes and is not a surrogate's code
 */

static void json_utf8_end(FAR struct pnut_json_s *json)
{
  uint32_t code = json->code;
  uint32_t least = json->bytes == 2 ? 0x80 : json->bytes == 3 ? 0x800 :
                                                                0x10000;

  if (code < least || code > 0x10ffff ||
      (code >= 0xd800 && code <= 0xdfff))
    {
      code = JSON_REPLACEMENT;
    }

  json_char(json, code);
}

/* A \u escape's code unit, surrogates paired */

static void json_unit(FAR struct pnut_json_s *json)
{
  uint16_t unit = json->unit;

  if (unit >= 0xd800 && unit <= 0xdbff)
    {
      json_lone_high(json);
      json->high = unit;
    }
  else if (unit >= 0xdc00 && unit <= 0xdfff)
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
          json_put_code(json, JSON_REPLACEMENT);
        }
    }
  else
    {
      json_char(json, unit == 0 ? JSON_REPLACEMENT : unit);
    }
}

static int json_hex(uint8_t c)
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

static void json_string_begin(FAR struct pnut_json_s *json, bool key)
{
  FAR struct pnut_json_level_s *level;

  if (key && json->skip == 0)
    {
      level = &json->path[json->depth - 1];
      level->keylen = 0;
      level->cut = false;
      level->key[0] = '\0';
    }
  else if (!key)
    {
      json_clear(json, PNUT_JSON_STRING);
    }

  json->inkey = key;
  json->escape = false;
  json->hex = 0;
  json->follow = 0;
  json->high = 0;
  json->state = JSON_STRING;
}

static void json_string_end(FAR struct pnut_json_s *json)
{
  json_lone_high(json);
  if (json->inkey)
    {
      json->inkey = false;
      json->state = JSON_COLON;
      return;
    }

  json_ended(json);
  json_emit(json, PNUT_JSON_VALUE);
}

/* A byte of a key or a string value */

static void json_string(FAR struct pnut_json_s *json, uint8_t c)
{
  int digit;

  if (json->hex > 0)
    {
      digit = json_hex(c);
      if (digit < 0)
        {
          json_fail(json, -EPROTO);
          return;
        }

      json->unit = (json->unit << 4) | digit;
      if (++json->hex == 5)
        {
          json->hex = 0;
          json_unit(json);
        }

      return;
    }

  if (json->escape)
    {
      json->escape = false;
      switch (c)
        {
          case 'u':
            json->hex = 1;
            json->unit = 0;
            return;

          case '"':
          case '\\':
          case '/':
            json_char(json, c);
            return;

          case 'b':
            json_char(json, '\b');
            return;

          case 'f':
            json_char(json, '\f');
            return;

          case 'n':
            json_char(json, '\n');
            return;

          case 'r':
            json_char(json, '\r');
            return;

          case 't':
            json_char(json, '\t');
            return;

          default:
            json_fail(json, -EPROTO);
            return;
        }
    }

  if (json->follow > 0)
    {
      if ((c & 0xc0) == 0x80)
        {
          json->code = (json->code << 6) | (c & 0x3f);
          if (--json->follow == 0)
            {
              json_utf8_end(json);
            }

          return;
        }

      /* A character cut short: U+FFFD for it, then this byte afresh */

      json->follow = 0;
      json_char(json, JSON_REPLACEMENT);
    }

  if (c == '"')
    {
      json_string_end(json);
    }
  else if (c == '\\')
    {
      json->escape = true;
    }
  else if (c < 0x20)
    {
      json_fail(json, -EPROTO);
    }
  else if (c < 0x80)
    {
      json_char(json, c);
    }
  else if (c >= 0xc2 && c <= 0xf4)
    {
      json->follow = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
      json->bytes = json->follow + 1;
      json->code = c & (0x3f >> json->follow);
    }
  else
    {
      json_char(json, JSON_REPLACEMENT);
    }
}

/* A byte of a number: false when it is past the number's end */

static bool json_number(FAR struct pnut_json_s *json, uint8_t c)
{
  uint8_t sub = json->sub;
  bool digit = json_digit(c);
  bool exp = c == 'e' || c == 'E';

  switch (sub)
    {
      case NUM_MINUS:
        sub = c == '0' ? NUM_ZERO : digit ? NUM_INT : UINT8_MAX;
        break;

      case NUM_ZERO:
      case NUM_INT:
        if (digit && sub == NUM_ZERO)
          {
            sub = UINT8_MAX;
          }
        else if (c == '.')
          {
            sub = NUM_DOT;
          }
        else if (exp)
          {
            sub = NUM_E;
          }
        else if (!digit)
          {
            return false;
          }

        break;

      case NUM_DOT:
        sub = digit ? NUM_FRAC : UINT8_MAX;
        break;

      case NUM_FRAC:
        if (exp)
          {
            sub = NUM_E;
          }
        else if (!digit)
          {
            return false;
          }

        break;

      case NUM_E:
        sub = c == '+' || c == '-' ? NUM_SIGN : digit ? NUM_EXP : UINT8_MAX;
        break;

      case NUM_SIGN:
        sub = digit ? NUM_EXP : UINT8_MAX;
        break;

      default:
        if (!digit)
          {
            return false;
          }

        break;
    }

  if (sub == UINT8_MAX)
    {
      json_fail(json, -EPROTO);
      return true;
    }

  json->sub = sub;
  json_put(json, (FAR const char *)&c, 1);
  return true;
}

/* Whether a number read so far is whole */

static bool json_number_whole(FAR struct pnut_json_s *json)
{
  return json->sub == NUM_ZERO || json->sub == NUM_INT ||
         json->sub == NUM_FRAC || json->sub == NUM_EXP;
}

/* An object or an array begins: given with its own path, then a level
 * more, of the path or, once that is full, passed over
 */

static void json_open(FAR struct pnut_json_s *json, bool array)
{
  FAR struct pnut_json_level_s *level;
  uint8_t bit;

  if (json->skip == PNUT_JSON_SKIP)
    {
      json_fail(json, -E2BIG);
      return;
    }

  json_clear(json, array ? PNUT_JSON_ARRAY : PNUT_JSON_OBJECT);
  if (!json_emit(json, PNUT_JSON_BEGIN))
    {
      return;
    }

  json->state = array ? JSON_FIRST : JSON_KEY_FIRST;
  if (json->depth == PNUT_JSON_DEPTH)
    {
      bit = 1 << (json->skip % 8);
      if (array)
        {
          json->arrays[json->skip / 8] |= bit;
        }
      else
        {
          json->arrays[json->skip / 8] &= ~bit;
        }

      json->skip++;
      return;
    }

  level = &json->path[json->depth++];
  level->index = 0;
  level->array = array;
  level->cut = false;
  level->keylen = 0;
  level->key[0] = '\0';
}

/* One ends: given with its own path, if that has room for it */

static void json_close(FAR struct pnut_json_s *json)
{
  uint8_t type = json_in_array(json) ? PNUT_JSON_ARRAY : PNUT_JSON_OBJECT;
  bool cut = false;

  if (json->skip > 0)
    {
      json->skip--;
      cut = json->cut;
    }
  else
    {
      json->depth--;
    }

  json_clear(json, type);
  json->cut = cut;
  json_ended(json);
  json_emit(json, PNUT_JSON_END);
}

/* The first byte of a value */

static void json_value(FAR struct pnut_json_s *json, uint8_t c)
{
  int i;

  if (json->skip > 0)
    {
      json->cut = true;           /* The object or array given last */
    }

  if (c == '{' || c == '[')
    {
      json_open(json, c == '[');
    }
  else if (c == '"')
    {
      json_string_begin(json, false);
    }
  else if (c == '-' || json_digit(c))
    {
      json_clear(json, PNUT_JSON_NUMBER);
      json->sub = c == '-' ? NUM_MINUS : c == '0' ? NUM_ZERO : NUM_INT;
      json_put(json, (FAR const char *)&c, 1);
      json->state = JSON_NUMBER;
    }
  else
    {
      for (i = 0; i < 3; i++)
        {
          if (c == (uint8_t)g_words[i][0])
            {
              json_clear(json, g_word_types[i]);
              json->word = i;
              json->sub = 1;
              json_put(json, (FAR const char *)&c, 1);
              json->state = JSON_WORD;
              return;
            }
        }

      json_fail(json, -EPROTO);
    }
}

/* One byte, in the state it comes in */

static void json_byte(FAR struct pnut_json_s *json, uint8_t c)
{
  FAR struct pnut_json_level_s *level;
  FAR const char *word;
  bool array;

  switch (json->state)
    {
      case JSON_START:
        if (c == 0xef && json->sub == 0)
          {
            json->state = JSON_BOM;
            json->sub = 1;
          }
        else if (json_space(c))
          {
            json->sub = 1;
          }
        else
          {
            json_value(json, c);
          }

        break;

      case JSON_BOM:
        if (c != (json->sub == 1 ? 0xbb : 0xbf))
          {
            json_fail(json, -EPROTO);
          }
        else if (++json->sub == 3)
          {
            json->state = JSON_START;
          }

        break;

      case JSON_VALUE:
      case JSON_FIRST:
        if (json->state == JSON_FIRST && c == ']')
          {
            json_close(json);
          }
        else if (!json_space(c))
          {
            json_value(json, c);
          }

        break;

      case JSON_KEY_FIRST:
      case JSON_KEY:
        if (json->state == JSON_KEY_FIRST && c == '}')
          {
            json_close(json);
          }
        else if (c == '"')
          {
            json_string_begin(json, true);
          }
        else if (!json_space(c))
          {
            json_fail(json, -EPROTO);
          }

        break;

      case JSON_COLON:
        if (c == ':')
          {
            json->state = JSON_VALUE;
          }
        else if (!json_space(c))
          {
            json_fail(json, -EPROTO);
          }

        break;

      case JSON_NEXT:
        array = json_in_array(json);
        level = &json->path[json->depth - 1];
        if (c == ',')
          {
            if (!array)
              {
                json->state = JSON_KEY;
              }
            else if (json->skip > 0)
              {
                json->state = JSON_VALUE;
              }
            else if (level->index == INT32_MAX)
              {
                json_fail(json, -E2BIG);
              }
            else
              {
                level->index++;
                json->state = JSON_VALUE;
              }
          }
        else if (c == (array ? ']' : '}'))
          {
            json_close(json);
          }
        else if (!json_space(c))
          {
            json_fail(json, -EPROTO);
          }

        break;

      case JSON_STRING:
        json_string(json, c);
        break;

      case JSON_NUMBER:
        if (!json_number(json, c))
          {
            /* Its end: the byte after it is the next state's, but after
             * the top value, where nothing more is read
             */

            json_ended(json);
            if (json_emit(json, PNUT_JSON_VALUE) &&
                json->state == JSON_NEXT)
              {
                json_byte(json, c);
              }
          }

        break;

      case JSON_WORD:
        word = g_words[json->word];
        if (c != (uint8_t)word[json->sub])
          {
            json_fail(json, -EPROTO);
            break;
          }

        json_put(json, (FAR const char *)&c, 1);
        if (word[++json->sub] == '\0')
          {
            json_ended(json);
            json_emit(json, PNUT_JSON_VALUE);
          }

        break;

      default:
        break;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void pnut_json_init(FAR struct pnut_json_s *json, pnut_json_cb_t cb,
                    FAR void *arg)
{
  memset(json, 0, sizeof(*json));
  json->cb = cb;
  json->arg = arg;
  json->state = JSON_START;
}

int pnut_json_feed(FAR struct pnut_json_s *json, FAR const char *data,
                   size_t len)
{
  size_t i;

  for (i = 0; i < len && json->state < JSON_DONE; i++)
    {
      json_byte(json, (uint8_t)data[i]);
    }

  if (json->state == JSON_ERROR)
    {
      return json->error;
    }

  return json->state == JSON_DONE ? 1 : 0;
}

int pnut_json_finish(FAR struct pnut_json_s *json)
{
  if (json->state == JSON_NUMBER && json->depth == 0 &&
      json_number_whole(json))
    {
      json->state = JSON_DONE;
      json_emit(json, PNUT_JSON_VALUE);
    }

  if (json->state == JSON_DONE)
    {
      return OK;
    }

  json_fail(json, -EPROTO);
  return json->error;
}

bool pnut_json_match(FAR const struct pnut_json_s *json,
                     FAR const char *pattern)
{
  FAR const struct pnut_json_level_s *level;
  FAR const char *at = pattern;
  uint32_t index;
  size_t n;
  size_t i;
  int depth = 0;

  if (*at == '\0')
    {
      return json->depth == 0;
    }

  for (; ; )
    {
      n = strcspn(at, "/");
      if (depth >= json->depth)
        {
          return false;
        }

      level = &json->path[depth++];
      if (n == 1 && at[0] == '*')
        {
          if (level->array)
            {
              return false;
            }
        }
      else if (n == 1 && at[0] == '#')
        {
          if (!level->array)
            {
              return false;
            }
        }
      else if (level->array)
        {
          if (n == 0 || n > 10)
            {
              return false;
            }

          for (i = 0, index = 0; i < n; i++)
            {
              if (!json_digit(at[i]) ||
                  index > (UINT32_MAX - (at[i] - '0')) / 10)
                {
                  return false;
                }

              index = index * 10 + (at[i] - '0');
            }

          if (index != level->index)
            {
              return false;
            }
        }
      else if (level->cut || level->keylen != n ||
               memcmp(level->key, at, n) != 0)
        {
          return false;
        }

      at += n;
      if (*at == '\0')
        {
          return depth == json->depth;
        }

      at++;
    }
}

FAR const char *pnut_json_key(FAR const struct pnut_json_s *json,
                              int level)
{
  if (level < 0 || level >= json->depth || json->path[level].array)
    {
      return NULL;
    }

  return json->path[level].key;
}

int32_t pnut_json_index(FAR const struct pnut_json_s *json, int level)
{
  if (level < 0 || level >= json->depth || !json->path[level].array)
    {
      return -1;
    }

  return (int32_t)json->path[level].index;
}

int pnut_json_fixed(FAR const struct pnut_json_s *json, int decimals,
                    FAR int32_t *out)
{
  FAR const char *s = json->value;
  uint64_t limit;
  uint64_t m = 0;
  uint64_t div;
  bool neg = false;
  bool eneg = false;
  int digits = 0;
  int exp = 0;
  int e = 0;

  if (json->type != PNUT_JSON_NUMBER || decimals < 0 || decimals > 9)
    {
      return -EINVAL;
    }

  if (json->cut)
    {
      return -ERANGE;
    }

  if (*s == '-')
    {
      neg = true;
      s++;
    }

  /* The first 18 digits that count, in m; the rest only shift it */

  for (; json_digit(*s); s++)
    {
      if (digits < 18)
        {
          m = m * 10 + (*s - '0');
          digits += m != 0;
        }
      else
        {
          e++;
        }
    }

  if (*s == '.')
    {
      for (s++; json_digit(*s); s++)
        {
          if (digits < 18)
            {
              m = m * 10 + (*s - '0');
              digits += m != 0;
              e--;
            }
        }
    }

  if (*s == 'e' || *s == 'E')
    {
      s++;
      eneg = *s == '-';
      if (*s == '-' || *s == '+')
        {
          s++;
        }

      for (; json_digit(*s); s++)
        {
          if (exp < 100000)
            {
              exp = exp * 10 + (*s - '0');
            }
        }
    }

  e += (eneg ? -exp : exp) + decimals;
  limit = neg ? (uint64_t)INT32_MAX + 1 : INT32_MAX;
  if (m == 0)
    {
      *out = 0;
      return OK;
    }

  if (e > 0)
    {
      for (; e > 0; e--)
        {
          if (m > limit)
            {
              return -ERANGE;
            }

          m *= 10;
        }
    }
  else if (e < 0)
    {
      if (e < -19)
        {
          m = 0;
        }
      else
        {
          for (div = 1; e < 0; e++)
            {
              div *= 10;
            }

          m = m / div + (m % div >= (div + 1) / 2 ? 1 : 0);
        }
    }

  if (m > limit)
    {
      return -ERANGE;
    }

  *out = neg ? (int32_t)(-(int64_t)m) : (int32_t)m;
  return OK;
}
