/****************************************************************************
 * pnut-os/src/lib/node.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* LoRa nodes' ids and links (pnut/node.h; RFC 0038, RFC 0039).  The meshes
 * whose ids have a known form are one table: another is a row more.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <strings.h>

#include <pnut/node.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NODE_GROUP      4         /* Digits between two spaces */
#define NODE_FIRST      8         /* A short one's first digits, and its */
#define NODE_LAST       4         /* last */
#define NODE_SHORT_MAX  16        /* An opaque id shown whole */
#define NODE_ELLIPSIS   "\xe2\x80\xa6"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct node_mesh_s
{
  FAR const char *mesh;           /* Its provider's id */
  FAR const char *label;          /* Its name */
  uint8_t digits;                 /* An id's hexadecimal digits, which are
                                   * the node's public key */
  uint8_t kinds;                  /* The last MeshNodeKind a link may say */
  FAR const char *link;           /* How its links start, small letters */
  FAR const char *add;            /* How one to a node goes on */
  FAR const char *name;           /* The parts of one: a node's name, */
  FAR const char *key;            /* its key */
  FAR const char *kind;           /* and its kind */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct node_mesh_s g_node_meshes[] =
{
  {
    PNUT_NODE_MESHCORE, "MeshCore", 64, 4,
    "meshcore://", "contact/add?", "name=", "public_key=", "type="
  }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A mesh whose ids' form is known, or NULL */

static FAR const struct node_mesh_s *node_mesh(FAR const char *mesh)
{
  size_t i;

  for (i = 0; i < sizeof(g_node_meshes) / sizeof(g_node_meshes[0]); i++)
    {
      if (strcmp(g_node_meshes[i].mesh, mesh) == 0)
        {
          return &g_node_meshes[i];
        }
    }

  return NULL;
}

static bool node_space(char ch)
{
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

/* A hexadecimal digit in small letters, or 0 for another character */

static char node_digit(char ch)
{
  if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))
    {
      return ch;
    }

  return ch >= 'A' && ch <= 'F' ? (char)(ch - 'A' + 'a') : 0;
}

static char node_capital(char ch)
{
  return ch >= 'a' && ch <= 'z' ? (char)(ch - 'a' + 'A') : ch;
}

/* Whether the text starts as the word does, both as far as the shorter
 * goes, in any letters, spaces in the text left out: a word half typed
 * starts so too.  *after is the text's rest.
 */

static bool node_starts(FAR const char *text, FAR const char *word,
                        FAR const char **after)
{
  for (; *word != '\0' && *text != '\0'; text++)
    {
      if (node_space(*text))
        {
          continue;
        }

      if (strncasecmp(text, word, 1) != 0)
        {
          return false;
        }

      word++;
    }

  *after = text;
  return true;
}

/* The key in a link: where the part that holds it starts, after a ? or an
 * &; or the text's end, with none yet
 */

static FAR const char *node_link_key(FAR const char *text,
                                     FAR const char *key)
{
  FAR const char *after;

  for (; *text != '\0'; text++)
    {
      if ((*text == '?' || *text == '&') &&
          node_starts(text + 1, key, &after))
        {
          return after;           /* The end, for a name half typed */
        }
    }

  return text;
}

/* A text put after the n bytes that out has, as far as there is room; and
 * how many it would have then
 */

static size_t node_put(FAR char *out, size_t size, size_t n,
                       FAR const char *text)
{
  if (n < size)
    {
      strlcpy(out + n, text, size - n);
    }

  return n + strlen(text);
}

/* ... and a name, each byte that a link may not have in a part's value as
 * %XX: all but what RFC 3986 calls unreserved
 */

static size_t node_put_name(FAR char *out, size_t size, size_t n,
                            FAR const char *name)
{
  static const char hex[] = "0123456789ABCDEF";
  char text[4];

  for (; *name != '\0'; name++)
    {
      if ((*name >= 'a' && *name <= 'z') || (*name >= 'A' && *name <= 'Z') ||
          (*name >= '0' && *name <= '9') || strchr("-._~", *name) != NULL)
        {
          text[0] = *name;
          text[1] = '\0';
        }
      else
        {
          text[0] = '%';
          text[1] = hex[(uint8_t)*name >> 4];
          text[2] = hex[(uint8_t)*name & 0xf];
          text[3] = '\0';
        }

      n = node_put(out, size, n, text);
    }

  return n;
}

/* A link to a node, as far as there is room, and its length with enough */

static size_t node_put_link(FAR const struct node_mesh_s *m,
                            FAR const char *id, FAR const char *name,
                            unsigned int kind, FAR char *out, size_t size)
{
  char text[2];
  size_t n;

  n = node_put(out, size, 0, m->link);
  n = node_put(out, size, n, m->add);
  if (name[0] != '\0')
    {
      n = node_put(out, size, n, m->name);
      n = node_put_name(out, size, n, name);
      n = node_put(out, size, n, "&");
    }

  n = node_put(out, size, n, m->key);
  n = node_put(out, size, n, id);
  if (kind > 0)
    {
      text[0] = (char)('0' + kind);
      text[1] = '\0';
      n = node_put(out, size, n, "&");
      n = node_put(out, size, n, m->kind);
      n = node_put(out, size, n, text);
    }

  return n;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *pnut_node_mesh(FAR const char *mesh)
{
  FAR const struct node_mesh_s *m = node_mesh(mesh);

  return m != NULL ? m->label : NULL;
}

int pnut_node_id(FAR const char *mesh, FAR const char *id, FAR char *out,
                 size_t size)
{
  FAR const struct node_mesh_s *m = node_mesh(mesh);
  size_t len = strlen(id);
  size_t i;

  if (mesh[0] == '\0' || len == 0 || (m != NULL && len != m->digits))
    {
      return -EINVAL;
    }

  for (i = 0; m != NULL && i < len; i++)
    {
      if (node_digit(id[i]) == 0)
        {
          return -EINVAL;
        }
    }

  if (len >= size)
    {
      return -E2BIG;
    }

  for (i = 0; i <= len; i++)
    {
      out[i] = m != NULL ? node_digit(id[i]) : id[i];
    }

  return OK;
}

int pnut_node_typed(FAR const char *mesh, FAR const char *text,
                    FAR char *out, size_t size,
                    FAR struct pnut_node_typed_s *typed)
{
  FAR const struct node_mesh_s *m = node_mesh(mesh);
  char id[PNUT_NODE_ID_MAX];
  struct pnut_node_typed_s t;
  FAR const char *after;
  size_t len;
  char ch;

  memset(&t, 0, sizeof(t));
  while (node_space(*text))
    {
      text++;
    }

  if (m == NULL)
    {
      len = strlen(text);
      while (len > 0 && node_space(text[len - 1]))
        {
          len--;
        }

      if (typed != NULL)
        {
          *typed = t;
        }

      if (len >= sizeof(id))
        {
          return -E2BIG;
        }

      memcpy(id, text, len);
      id[len] = '\0';
      return pnut_node_id(mesh, id, out, size);
    }

  t.whole = m->digits;
  t.link  = *text != '\0' && node_starts(text, m->link, &after);
  if (t.link)
    {
      text = node_link_key(after, m->key);
    }

  for (; *text != '\0' && !(t.link && *text == '&'); text++)
    {
      if (node_space(*text))
        {
          continue;
        }

      ch = node_digit(*text);
      if (ch == 0)
        {
          t.wrong = true;
          continue;
        }

      if (t.digits < sizeof(id) - 1)
        {
          id[t.digits] = ch;
        }

      if (t.digits < UINT16_MAX)
        {
          t.digits++;
        }
    }

  if (typed != NULL)
    {
      *typed = t;
    }

  if (t.wrong || t.digits != t.whole)
    {
      return -EINVAL;
    }

  id[t.digits] = '\0';
  return pnut_node_id(mesh, id, out, size);
}

size_t pnut_node_spaced(FAR const char *mesh, FAR const char *id,
                        FAR char *out, size_t size)
{
  bool known = pnut_node_mesh(mesh) != NULL;
  size_t space;
  size_t o = 0;
  size_t i;

  if (size == 0)
    {
      return 0;
    }

  for (i = 0; id[i] != '\0'; i++)
    {
      space = known && i > 0 && i % NODE_GROUP == 0 ? 1 : 0;
      if (o + space + 1 >= size)
        {
          break;                  /* Cut, never at a space */
        }

      if (space > 0)
        {
          out[o++] = ' ';
        }

      out[o++] = known ? node_capital(id[i]) : id[i];
    }

  out[o] = '\0';
  return o;
}

size_t pnut_node_short(FAR const char *mesh, FAR const char *id,
                       FAR char *out, size_t size)
{
  char text[NODE_FIRST + 1];
  size_t len = strlen(id);
  size_t first = NODE_FIRST;
  size_t last;
  size_t n;

  if (len <= NODE_SHORT_MAX || size < PNUT_NODE_SHORT_MAX)
    {
      return pnut_node_spaced(mesh, id, out, size);
    }

  /* Cut between characters: another mesh's id may be any text */

  while (first > 0 && ((uint8_t)id[first] & 0xc0) == 0x80)
    {
      first--;
    }

  last = len - NODE_LAST;
  while (id[last] != '\0' && ((uint8_t)id[last] & 0xc0) == 0x80)
    {
      last++;
    }

  memcpy(text, id, first);
  text[first] = '\0';
  n = pnut_node_spaced(mesh, text, out, size);
  strlcpy(out + n, " " NODE_ELLIPSIS " ", size - n);
  n += sizeof(" " NODE_ELLIPSIS " ") - 1;
  return n + pnut_node_spaced(mesh, id + last, out + n, size - n);
}

size_t pnut_node_brief(FAR const char *mesh, FAR const char *id,
                       FAR char *out, size_t size)
{
  size_t n = 0;

  if (size == 0)
    {
      return 0;
    }

  if (pnut_node_mesh(mesh) != NULL && size > NODE_GROUP)
    {
      while (n < NODE_GROUP && node_digit(id[n]) != 0)
        {
          out[n] = node_capital(id[n]);
          n++;
        }
    }

  n = n == NODE_GROUP ? n : 0;    /* All four, or none */
  out[n] = '\0';
  return n;
}

bool pnut_node_has_key(FAR const char *mesh, FAR const char *id)
{
  FAR const struct node_mesh_s *m = node_mesh(mesh);
  char key[PNUT_NODE_ID_MAX];

  return m != NULL && pnut_node_id(mesh, id, key, sizeof(key)) == OK;
}

int pnut_node_link(FAR const char *mesh, FAR const char *id,
                   FAR const char *name, unsigned int kind, FAR char *out,
                   size_t size)
{
  FAR const struct node_mesh_s *m = node_mesh(mesh);
  char key[PNUT_NODE_ID_MAX];

  if (m == NULL)
    {
      return -ENOTSUP;
    }

  if (kind > m->kinds || pnut_node_id(mesh, id, key, sizeof(key)) < 0)
    {
      return -EINVAL;
    }

  if (node_put_link(m, key, name, kind, NULL, 0) >= size)
    {
      return -E2BIG;
    }

  node_put_link(m, key, name, kind, out, size);
  return OK;
}

int pnut_node_which(FAR const char *text, FAR const char **mesh)
{
  char id[PNUT_NODE_ID_MAX];
  int found = 0;
  size_t i;

  *mesh = NULL;
  for (i = 0; i < sizeof(g_node_meshes) / sizeof(g_node_meshes[0]); i++)
    {
      if (pnut_node_typed(g_node_meshes[i].mesh, text, id, sizeof(id),
                          NULL) == OK)
        {
          *mesh = found == 0 ? g_node_meshes[i].mesh : NULL;
          found++;
        }
    }

  return found;
}
