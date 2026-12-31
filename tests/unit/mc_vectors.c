/****************************************************************************
 * pnut-os/tests/unit/mc_vectors.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A reader of MeshCore's test vectors (mc_vectors.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include "mc_vectors.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mcv_line
 *
 * Description:
 *   The next line that says something, without its end: 1, 0 at the file's
 *   end, or -EINVAL for one longer than there is room for.
 *
 ****************************************************************************/

static int mcv_line(FAR struct mcv_s *v)
{
  size_t len;

  while (fgets(v->line, sizeof(v->line), v->file) != NULL)
    {
      len = strlen(v->line);
      if (len > 0 && v->line[len - 1] == '\n')
        {
          v->line[len - 1] = '\0';
        }
      else if (!feof(v->file))
        {
          return -EINVAL;
        }

      if (v->line[0] != '#' && v->line[0] != '\0')
        {
          return 1;
        }
    }

  return ferror(v->file) ? -EINVAL : 0;
}

static int mcv_digit(char c)
{
  if (c >= '0' && c <= '9')
    {
      return c - '0';
    }

  c |= 0x20;
  return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/****************************************************************************
 * Name: mcv_ended
 *
 * Description:
 *   The line read last is the file's last one: zero when it has the number
 *   of what came before it, and nothing follows; or -EINVAL.
 *
 ****************************************************************************/

static int mcv_ended(FAR struct mcv_s *v)
{
  char more;
  int count;

  if (sscanf(v->line, "end %d%c", &count, &more) != 1 ||
      count != v->count || mcv_line(v) != 0)
    {
      return -EINVAL;
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mcv_open, mcv_close
 ****************************************************************************/

int mcv_open(FAR struct mcv_s *v, FAR const char *path)
{
  v->ahead   = false;
  v->count   = 0;
  v->nfields = 0;
  v->file    = fopen(path, "r");
  return v->file == NULL ? -errno : 0;
}

void mcv_close(FAR struct mcv_s *v)
{
  if (v->file != NULL)
    {
      fclose(v->file);
    }

  v->file    = NULL;
  v->nfields = 0;
}

/****************************************************************************
 * Name: mcv_next
 ****************************************************************************/

int mcv_next(FAR struct mcv_s *v)
{
  FAR char *space;
  bool vector;
  bool end;

  v->nfields = 0;
  while (v->ahead || mcv_line(v) > 0)
    {
      vector = strncmp(v->line, "vector ", 7) == 0;
      end    = strncmp(v->line, "end ", 4) == 0;
      if ((vector || end) && v->nfields > 0)
        {
          v->ahead = true;
          return 1;
        }

      if (end)
        {
          v->ahead = true;
          return mcv_ended(v);
        }

      if (vector)
        {
          v->count++;
        }
      else if (v->nfields == 0)
        {
          return -EINVAL;
        }

      v->ahead = false;
      space    = strchr(v->line, ' ');
      if (space == NULL || v->nfields == MCV_FIELDS)
        {
          return -EINVAL;
        }

      strcpy(v->fields[v->nfields].text, v->line);
      v->fields[v->nfields].text[space - v->line] = '\0';
      v->fields[v->nfields].value =
        v->fields[v->nfields].text + (space - v->line) + 1;
      v->nfields++;
    }

  return -EINVAL;
}

/****************************************************************************
 * Name: mcv_find
 ****************************************************************************/

int mcv_find(FAR struct mcv_s *v, FAR const char *name)
{
  int ret;

  rewind(v->file);
  v->ahead = false;
  v->count = 0;
  while ((ret = mcv_next(v)) > 0)
    {
      if (strcmp(mcv_field(v, "vector"), name) == 0)
        {
          break;
        }
    }

  return ret;
}

/****************************************************************************
 * Name: mcv_field, mcv_nth
 ****************************************************************************/

FAR const char *mcv_field(FAR const struct mcv_s *v, FAR const char *name)
{
  return mcv_nth(v, name, 0);
}

FAR const char *mcv_nth(FAR const struct mcv_s *v, FAR const char *name,
                        int nth)
{
  int i;

  for (i = 0; i < v->nfields; i++)
    {
      if (strcmp(v->fields[i].text, name) == 0 && nth-- == 0)
        {
          return v->fields[i].value;
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: mcv_hex, mcv_bytes, mcv_number
 ****************************************************************************/

int mcv_hex(FAR const char *value, FAR uint8_t *buf, size_t size)
{
  size_t len;
  size_t i;

  if (value == NULL)
    {
      return -ENOENT;
    }

  if (strcmp(value, "-") == 0)
    {
      return 0;
    }

  len = strlen(value);
  if (len == 0 || len % 2 != 0)
    {
      return -EINVAL;
    }

  for (i = 0; i < len; i++)
    {
      if (mcv_digit(value[i]) < 0)
        {
          return -EINVAL;
        }
    }

  if (len / 2 > size)
    {
      return -E2BIG;
    }

  for (i = 0; i < len; i += 2)
    {
      buf[i / 2] = mcv_digit(value[i]) << 4 | mcv_digit(value[i + 1]);
    }

  return len / 2;
}

int mcv_bytes(FAR const struct mcv_s *v, FAR const char *name,
              FAR uint8_t *buf, size_t size)
{
  return mcv_hex(mcv_field(v, name), buf, size);
}

int mcv_number(FAR const struct mcv_s *v, FAR const char *name,
               FAR int64_t *number)
{
  FAR const char *value = mcv_field(v, name);
  char more;

  if (value == NULL)
    {
      return -ENOENT;
    }

  return sscanf(value, "%" SCNd64 "%c", number, &more) == 1 ? 0 : -EINVAL;
}

/****************************************************************************
 * Name: mcv_text
 ****************************************************************************/

int mcv_text(FAR struct mcv_s *v, FAR struct mcv_text_s *text)
{
  char hex[2 * MCV_BYTES + 1];
  unsigned int taken;
  unsigned int strict;
  char more;

  if (mcv_line(v) <= 0)
    {
      return -EINVAL;
    }

  if (strncmp(v->line, "end ", 4) == 0)
    {
      return mcv_ended(v);
    }

  if (sscanf(v->line, "utf8 %512s %u %u %d%c", hex, &taken, &strict,
             &text->name, &more) != 4 || taken > 1 || strict > 1)
    {
      return -EINVAL;
    }

  v->count++;
  text->taken  = taken;
  text->strict = strict;
  text->len    = mcv_hex(hex, text->bytes, sizeof(text->bytes));
  return text->len < 0 ? -EINVAL : 1;
}
