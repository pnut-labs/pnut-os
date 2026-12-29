/****************************************************************************
 * pnut-os/src/apps/phone/phone_words.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Phone app's words: a name's initials, a number grouped or as it is
 * dialled, a kind's name, a call as Recent says it, a time as a number's
 * screen says it, a contact's name.  None logs a name or a number.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "phoneapp.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The length of the UTF-8 character at s (1 for a stray byte) */

static size_t phone_char_len(FAR const char *s)
{
  uint8_t c = (uint8_t)s[0];
  size_t n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 :
             c >= 0xc0 ? 2 : 1;
  size_t i;

  for (i = 1; i < n; i++)
    {
      if (((uint8_t)s[i] & 0xc0) != 0x80)
        {
          return 1;
        }
    }

  return n;
}

/* The character at s put at out + o, an ASCII letter in capitals; the
 * new length, or o when it does not fit
 */

static size_t phone_put_char(FAR const char *s, FAR char *out, size_t o,
                             size_t size)
{
  size_t n = phone_char_len(s);

  if (o + n >= size)
    {
      return o;
    }

  memcpy(out + o, s, n);
  if (n == 1 && out[o] >= 'a' && out[o] <= 'z')
    {
      out[o] = out[o] - 'a' + 'A';
    }

  out[o + n] = '\0';
  return o + n;
}

static size_t phone_done(int n, size_t size)
{
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t phoneapp_initials(FAR const char *name, FAR char *out, size_t size)
{
  FAR const char *first;
  FAR const char *last = NULL;
  FAR const char *p;
  size_t o = 0;

  if (size == 0)
    {
      return 0;
    }

  out[0] = '\0';
  while (*name == ' ')
    {
      name++;
    }

  /* A number, or nothing: no initials (its lead is an icon) */

  if (*name == '\0' || *name == '+' || (*name >= '0' && *name <= '9'))
    {
      return 0;
    }

  first = name;
  for (p = name; *p != '\0'; p++)
    {
      if (p[0] == ' ' && p[1] != ' ' && p[1] != '\0')
        {
          last = p + 1;
        }
    }

  o = phone_put_char(first, out, o, size);
  if (last != NULL)
    {
      return phone_put_char(last, out, o, size);
    }

  /* One word: its first two characters */

  p = first + phone_char_len(first);
  if (*p != '\0' && *p != ' ')
    {
      o = phone_put_char(p, out, o, size);
    }

  return o;
}

size_t phoneapp_group(FAR const char *number, FAR char *out, size_t size)
{
  FAR const char *p = number;
  FAR const char *rest;
  size_t n = 0;
  size_t o = 0;
  size_t len;
  size_t i;

  if (size == 0)
    {
      return 0;
    }

  if (*p == '+')
    {
      p++;
    }

  for (i = 0; p[i] != '\0'; i++)
    {
      if (p[i] < '0' || p[i] > '9')
        {
          break;
        }

      n++;
    }

  /* Spaces or other marks in it, or short: as it is */

  if (p[n] != '\0' || n < 5 || n >= 2 * size / 3)
    {
      return phone_done(snprintf(out, size, "%s", number), size);
    }

  /* A country code, taken as two digits, then the rest in threes from
   * its end
   */

  rest = p;
  if (number[0] == '+')
    {
      o = phone_done(snprintf(out, size, "+%.2s ", p), size);
      rest = p + 2;
    }

  len = strlen(rest);
  for (i = 0; i < len; i++)
    {
      if (i > 0 && (len - i) % 3 == 0)
        {
          out[o++] = ' ';
        }

      out[o++] = rest[i];
    }

  out[o] = '\0';
  return o;
}

size_t phoneapp_dialable(FAR const char *number, FAR char *out, size_t size)
{
  FAR const char *p;
  size_t o = 0;
  bool digit = false;

  if (size == 0)
    {
      return 0;
    }

  for (p = number; *p != '\0' && o + 1 < size; p++)
    {
      if ((*p >= '0' && *p <= '9') || *p == '*' || *p == '#' ||
          (*p == '+' && o == 0))
        {
          digit = digit || (*p >= '0' && *p <= '9');
          out[o++] = *p;
        }
    }

  out[digit ? o : 0] = '\0';
  return digit ? o : 0;
}

FAR const char *phoneapp_kind(int kind)
{
  switch (kind)
    {
      case PNUT_CONTACTS_NUMBER_KIND_MOBILE:
        return _("Mobile");

      case PNUT_CONTACTS_NUMBER_KIND_HOME:
        return _("Home");

      case PNUT_CONTACTS_NUMBER_KIND_WORK:
        return _("Work");

      default:
        return _("Other");
    }
}

size_t phoneapp_describe(FAR const pnut_contacts_call_t *call,
                         FAR char *out, size_t size)
{
  char length[24];
  bool in = call->direction == PNUT_CONTACTS_CALL_DIRECTION_IN;

  switch (call->result)
    {
      case PNUT_CONTACTS_CALL_RESULT_MISSED:
        return phone_done(snprintf(out, size, "%s", _("Missed")), size);

      case PNUT_CONTACTS_CALL_RESULT_DECLINED:
        return phone_done(snprintf(out, size, "%s", _("Declined")), size);

      case PNUT_CONTACTS_CALL_RESULT_UNANSWERED:
        return phone_done(snprintf(out, size, "%s",
                                   _("Outgoing \xc2\xb7 no answer")),
                          size);

      default:
        break;
    }

  if (call->seconds < 60)
    {
      snprintf(length, sizeof(length), _("%u s"),
               (unsigned int)call->seconds);
    }
  else
    {
      snprintf(length, sizeof(length), _("%u min"),
               (unsigned int)((call->seconds + 30) / 60));
    }

  return phone_done(snprintf(out, size, in ? _("Incoming \xc2\xb7 %s") :
                             _("Outgoing \xc2\xb7 %s"), length), size);
}

size_t phoneapp_stamp(FAR const struct pnut_tz_s *tz, time_t now,
                      time_t at, FAR char *out, size_t size)
{
  struct tm t;
  struct tm n;

  pnut_tz_local(tz, now, &n, NULL);
  pnut_tz_local(tz, at, &t, NULL);
  if (t.tm_year == n.tm_year && t.tm_yday == n.tm_yday)
    {
      return phone_done(snprintf(out, size, "%02d:%02d", t.tm_hour,
                                 t.tm_min), size);
    }

  if (t.tm_year == n.tm_year)
    {
      return phone_done(snprintf(out, size, "%02d.%02d %02d:%02d",
                                 t.tm_mday, t.tm_mon + 1, t.tm_hour,
                                 t.tm_min), size);
    }

  return phone_done(snprintf(out, size, "%02d.%02d.%04d", t.tm_mday,
                             t.tm_mon + 1, t.tm_year + 1900), size);
}

size_t phoneapp_name(FAR const pnut_contacts_contact_t *c, FAR char *out,
                     size_t size)
{
  if (c->show_as[0] != '\0')
    {
      return phone_done(snprintf(out, size, "%s", c->show_as), size);
    }

  if (c->first[0] != '\0' || c->last[0] != '\0')
    {
      return phone_done(snprintf(out, size, "%s%s%s", c->first,
                                 c->first[0] != '\0' && c->last[0] != '\0' ?
                                 " " : "", c->last), size);
    }

  if (c->numbers_count > 0)
    {
      return phone_done(snprintf(out, size, "%s",
                                 c->numbers[c->default_number <
                                            c->numbers_count ?
                                            c->default_number : 0].number),
                        size);
    }

  if (c->emails_count > 0)
    {
      return phone_done(snprintf(out, size, "%s", c->emails[0].address),
                        size);
    }

  if (c->nodes_count > 0)
    {
      return pnut_node_short(c->nodes[0].mesh, c->nodes[0].id, out, size);
    }

  out[0] = '\0';
  return 0;
}

size_t phoneapp_cut(FAR const char *text, FAR char *out, size_t size)
{
  size_t len = strlen(text);

  if (size == 0)
    {
      return 0;
    }

  if (len >= size)
    {
      len = size - 1;
      while (len > 0 && ((uint8_t)text[len] & 0xc0) == 0x80)
        {
          len--;
        }
    }

  memcpy(out, text, len);
  out[len] = '\0';
  return len;
}
