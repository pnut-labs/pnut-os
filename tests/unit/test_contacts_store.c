/****************************************************************************
 * pnut-os/tests/unit/test_contacts_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The contacts' files (RFC 0038) without the service: numbers' keys,
 * contacts put, listed, matched, deleted, the same after a restart; ids
 * never given twice; a stale revision refused; the list's cursor;
 * contacts by the digits typed, for Dial; the limit; an index missing,
 * damaged or of another country made again; LoRa nodes matched by their
 * whole ids, on any mesh; a store an older image wrote.  Only made-up
 * names, numbers and keys.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/node.h>

#include "contacts_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC      PNUT_NODE_MESHCORE
#define MT      "org.pnut.mesh.mt"
#define OTHER   "org.example.mesh"

/* Made-up keys, as they are kept */

#define KEY_ROWAN \
  "c3d40123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"
#define KEY_ILSE \
  "5c1e0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];

/* A store as an image of 2026-12-24 wrote it, byte for byte: Rowan (1), a
 * favourite with a number, a node on the first mesh, its key in capitals,
 * and one on the second; Ridge hut (2), with a part of a key alone; the
 * index of the folder Rowan is in, of the format before
 */

static const uint8_t g_old_rowan[] =
{
  0x08, 0x01, 0x12, 0x05, 0x52, 0x6f, 0x77, 0x61, 0x6e, 0x22, 0x05, 0x52,
  0x6f, 0x77, 0x61, 0x6e, 0x2a, 0x11, 0x0a, 0x0f, 0x2b, 0x31, 0x20, 0x30,
  0x30, 0x30, 0x20, 0x35, 0x35, 0x35, 0x20, 0x30, 0x31, 0x30, 0x37, 0x42,
  0x42, 0x12, 0x40, 0x43, 0x33, 0x44, 0x34, 0x30, 0x31, 0x32, 0x33, 0x34,
  0x35, 0x36, 0x37, 0x38, 0x39, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x30,
  0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x41, 0x42, 0x43,
  0x44, 0x45, 0x46, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38,
  0x39, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x30, 0x31, 0x32, 0x33, 0x34,
  0x35, 0x36, 0x37, 0x38, 0x39, 0x41, 0x42, 0x42, 0x0d, 0x08, 0x01, 0x12,
  0x09, 0x6e, 0x6f, 0x64, 0x65, 0x2d, 0x30, 0x61, 0x31, 0x62, 0x48, 0x01,
  0x52, 0x2d, 0x75, 0x72, 0x6e, 0x3a, 0x75, 0x75, 0x69, 0x64, 0x3a, 0x34,
  0x66, 0x34, 0x37, 0x34, 0x62, 0x66, 0x38, 0x2d, 0x63, 0x30, 0x63, 0x32,
  0x2d, 0x34, 0x30, 0x61, 0x35, 0x2d, 0x62, 0x61, 0x36, 0x30, 0x2d, 0x35,
  0x31, 0x66, 0x30, 0x61, 0x37, 0x66, 0x30, 0x32, 0x64, 0x62, 0x33, 0x58,
  0xe8, 0x07
};

static const uint8_t g_old_ridge[] =
{
  0x08, 0x02, 0x22, 0x09, 0x52, 0x69, 0x64, 0x67, 0x65, 0x20, 0x68, 0x75,
  0x74, 0x42, 0x06, 0x12, 0x04, 0x32, 0x62, 0x39, 0x31, 0x52, 0x2d, 0x75,
  0x72, 0x6e, 0x3a, 0x75, 0x75, 0x69, 0x64, 0x3a, 0x62, 0x38, 0x35, 0x66,
  0x32, 0x66, 0x63, 0x31, 0x2d, 0x36, 0x64, 0x62, 0x31, 0x2d, 0x34, 0x39,
  0x34, 0x33, 0x2d, 0x38, 0x63, 0x33, 0x30, 0x2d, 0x32, 0x31, 0x36, 0x39,
  0x61, 0x38, 0x30, 0x37, 0x36, 0x63, 0x34, 0x30, 0x58, 0xd0, 0x0f
};

static const uint8_t g_old_index[] =
{
  0x08, 0x00, 0x0a, 0x06, 0x08, 0x01, 0x12, 0x02, 0x34, 0x38, 0xbe, 0xaa,
  0xc2, 0xb9, 0x2b, 0x00, 0x12, 0x29, 0x08, 0x01, 0x12, 0x05, 0x52, 0x6f,
  0x77, 0x61, 0x6e, 0x1a, 0x05, 0x52, 0x6f, 0x77, 0x61, 0x6e, 0x2a, 0x0f,
  0x2b, 0x31, 0x20, 0x30, 0x30, 0x30, 0x20, 0x35, 0x35, 0x35, 0x20, 0x30,
  0x31, 0x30, 0x37, 0x32, 0x04, 0x1b, 0xb0, 0x54, 0x00, 0x38, 0x01, 0xe5,
  0x49, 0x47, 0x7d
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void cst_clean(void)
{
  char cmd[96];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
}

static int cst_setup(void **state)
{
  static int n;

  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-cstore-%d-%d", (int)getpid(),
           n++);
  cst_clean();
  return 0;
}

static int cst_teardown(void **state)
{
  cst_clean();
  return 0;
}

static uint32_t cst_key(FAR const char *number, FAR const char *country)
{
  uint32_t key = 0;

  assert_int_equal(cstore_key(number, country, &key), 0);
  return key;
}

static void cst_contact(FAR pnut_contacts_contact_t *c,
                        FAR const char *show_as, FAR const char *number,
                        bool favourite)
{
  memset(c, 0, sizeof(*c));
  strlcpy(c->show_as, show_as, sizeof(c->show_as));
  if (number != NULL)
    {
      c->numbers_count = 1;
      strlcpy(c->numbers[0].number, number, sizeof(c->numbers[0].number));
    }

  c->favourite = favourite;
}

/* A put, as the service does it: planned, run, committed */

static int cst_put(FAR struct cstore_s *s, FAR pnut_contacts_contact_t *c,
                   int64_t now)
{
  static struct cstore_put_s put;
  int ret;

  ret = cstore_plan_put(s, c, now, &put);
  if (ret < 0)
    {
      return ret;
    }

  cstore_put_run(&put);
  if (put.ret < 0)
    {
      return put.ret;
    }

  cstore_put_commit(s, &put);
  c->id       = put.contact.id;
  c->revision = put.contact.revision;
  strlcpy(c->uid, put.contact.uid, sizeof(c->uid));
  return OK;
}

/* A node of a contact's; one it is to have more */

static void cst_node(FAR pnut_contacts_contact_t *c, FAR const char *mesh,
                     FAR const char *id)
{
  FAR pnut_contacts_node_t *node = &c->nodes[c->nodes_count++];

  strlcpy(node->mesh, mesh, sizeof(node->mesh));
  strlcpy(node->id, id, sizeof(node->id));
}

/* Whose a node is, as the service asks it; how many files it read */

static int cst_whose(FAR struct cstore_s *s, FAR const char *mesh,
                     FAR const char *id, FAR pnut_contacts_match_t *m)
{
  static struct cstore_node_s work;
  pnut_contacts_node_t node;
  int files;

  memset(&node, 0, sizeof(node));
  strlcpy(node.mesh, mesh, sizeof(node.mesh));
  strlcpy(node.id, id, sizeof(node.id));
  files = cstore_plan_node(s, &node, &work);
  if (files > 0)
    {
      cstore_node_run(&work);
      if (work.ret < 0)
        {
          return work.ret;
        }
    }

  *m = work.match;
  return files;
}

/* A file of the store's written, or replaced, as another image did */

static void cst_write(FAR const char *name, FAR const uint8_t *data,
                      size_t len)
{
  char path[128];
  int fd;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, data, len), len);
  close(fd);
}

static uint32_t cst_add(FAR struct cstore_s *s, FAR const char *show_as,
                        FAR const char *number, bool favourite)
{
  pnut_contacts_contact_t c;

  cst_contact(&c, show_as, number, favourite);
  assert_int_equal(cst_put(s, &c, 1000), 0);
  assert_true(c.id > 0);
  return c.id;
}

static int cst_delete(FAR struct cstore_s *s, uint32_t id)
{
  struct cstore_del_s del;
  int ret;

  ret = cstore_plan_delete(s, id, &del);
  if (ret < 0)
    {
      return ret;
    }

  cstore_delete_run(&del);
  if (del.ret == OK)
    {
      cstore_delete_commit(s, id);
    }

  return del.ret;
}

static int cst_get(FAR struct cstore_s *s, uint32_t id,
                   FAR pnut_contacts_contact_t *c)
{
  static struct cstore_get_s get;
  int ret;

  ret = cstore_plan_get(s, id, &get);
  if (ret < 0)
    {
      return ret;
    }

  cstore_get_run(&get);
  *c = get.contact;
  return get.ret;
}

static void cst_open(FAR struct cstore_s *s, FAR const char *country,
                     uint32_t max)
{
  cstore_init(s, g_dir, country, max);
  assert_int_equal(cstore_load(s), 0);
}

/* The whole list, page by page */

static uint32_t cst_list(FAR struct cstore_s *s, FAR uint32_t *ids,
                         uint32_t max)
{
  static pnut_contacts_page_t page;
  pnut_contacts_list_request_t in;
  uint32_t n = 0;
  pb_size_t i;

  memset(&in, 0, sizeof(in));
  for (; ; )
    {
      cstore_list(s, &in, &page);
      for (i = 0; i < page.rows_count && n < max; i++)
        {
          ids[n++] = page.rows[i].id;
        }

      if (!page.more)
        {
          return n;
        }

      in.after           = page.rows[page.rows_count - 1].id;
      in.after_favourite = page.rows[page.rows_count - 1].favourite;
      strlcpy(in.after_name, page.rows[page.rows_count - 1].name,
              sizeof(in.after_name));
    }
}

/* A page of MatchPart, as the service gives it: planned from memory,
 * the numbers not the default read from their files
 */

static FAR const pnut_contacts_page_t *
cst_part(FAR struct cstore_s *s, FAR const char *digits,
         FAR const pnut_contacts_row_t *after)
{
  static struct cstore_part_s part;
  pnut_contacts_match_part_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.digits, digits, sizeof(in.digits));
  if (after != NULL)
    {
      in.after           = after->id;
      in.after_favourite = after->favourite;
      strlcpy(in.after_name, after->name, sizeof(in.after_name));
    }

  if (cstore_plan_part(s, &in, &part) > 0)
    {
      cstore_part_run(&part);
    }

  return &part.page;
}

/****************************************************************************
 * Name: test_cstore_key
 *
 * Description:
 *   RFC 0038's examples: one number however it is typed, in Poland and in
 *   the United Kingdom; 00 as +; short numbers alone; a country whose
 *   numbers are shorter than 9 digits; no digit, no key.
 *
 ****************************************************************************/

static void test_cstore_key(void **state)
{
  uint32_t key;

  assert_int_equal(cst_key("+48 601 234 567", "48"),
                   cst_key("601234567", "48"));
  assert_int_equal(cst_key("0048 601-234-567", "48"),
                   cst_key("601234567", "48"));
  assert_int_equal(cst_key("+48 601 234 567", ""),
                   cst_key("601 234 567", ""));
  assert_int_equal(cst_key("+44 7700 900123", "44"),
                   cst_key("07700 900123", "44"));
  assert_int_equal(cst_key("+45 12 34 56 78", "45"),
                   cst_key("12345678", "45"));

  assert_int_equal(cst_key("112", "48"), cst_key("112", "48"));
  assert_int_not_equal(cst_key("112", "48"), cst_key("000000112", "48"));
  assert_int_not_equal(cst_key("112", "48"), cst_key("0112", "48"));
  assert_int_not_equal(cst_key("112", "48"), cst_key("600000112", "48"));
  assert_int_not_equal(cst_key("601234567", "48"),
                       cst_key("601234568", "48"));

  assert_int_equal(cstore_key("", "48", &key), -EINVAL);
  assert_int_equal(cstore_key("Mama", "48", &key), -EINVAL);
}

/****************************************************************************
 * Name: test_cstore_name_check
 *
 * Description:
 *   A row's name from Show as, the names, the number or the email; what
 *   cannot be kept refused.
 *
 ****************************************************************************/

static void test_cstore_name_check(void **state)
{
  pnut_contacts_contact_t c;
  char name[CSTORE_NAME_MAX];

  cst_contact(&c, "Mama", "+48 600 000 001", false);
  strlcpy(c.first, "Anna", sizeof(c.first));
  cstore_name(&c, name, sizeof(name));
  assert_string_equal(name, "Mama");
  assert_int_equal(cstore_check(&c), 0);

  c.show_as[0] = '\0';
  strlcpy(c.last, "Example", sizeof(c.last));
  cstore_name(&c, name, sizeof(name));
  assert_string_equal(name, "Anna Example");

  c.first[0] = '\0';
  cstore_name(&c, name, sizeof(name));
  assert_string_equal(name, "Example");

  c.last[0] = '\0';
  cstore_name(&c, name, sizeof(name));
  assert_string_equal(name, "+48 600 000 001");

  memset(&c, 0, sizeof(c));
  assert_int_equal(cstore_check(&c), -EINVAL);
  c.emails_count = 1;
  strlcpy(c.emails[0].address, "ola@example.org",
          sizeof(c.emails[0].address));
  cstore_name(&c, name, sizeof(name));
  assert_string_equal(name, "ola@example.org");
  assert_int_equal(cstore_check(&c), 0);

  c.default_number = 1;
  assert_int_equal(cstore_check(&c), -EINVAL);

  cst_contact(&c, "Biuro", "no digits", false);
  assert_int_equal(cstore_check(&c), -EINVAL);
}

/****************************************************************************
 * Name: test_cstore_life
 *
 * Description:
 *   Contacts put, got, listed (favourites first), replaced, deleted; all
 *   of it the same after a restart, from the indexes; a stale revision
 *   refused; an id deleted never given again, even after a restart.
 *
 ****************************************************************************/

static void test_cstore_life(void **state)
{
  static pnut_contacts_contact_t c;
  static pnut_contacts_contact_t got;
  struct cstore_s s;
  pnut_contacts_match_t m;
  uint32_t ids[8];
  uint32_t a;
  uint32_t b;
  uint32_t z;
  int64_t rev;

  cst_open(&s, "48", 1000);
  a = cst_add(&s, "Zenon Example", "+48 600 000 003", false);
  b = cst_add(&s, "ada example", "600 000 001", false);
  z = cst_add(&s, "Mama", "+48 600 000 002", true);
  assert_int_equal(cst_list(&s, ids, 8), 3);
  assert_int_equal(ids[0], z);
  assert_int_equal(ids[1], b);
  assert_int_equal(ids[2], a);

  assert_int_equal(cst_get(&s, b, &got), 0);
  assert_string_equal(got.show_as, "ada example");
  assert_string_equal(got.numbers[0].number, "600 000 001");
  assert_int_equal(got.revision, 1000);
  assert_memory_equal(got.uid, "urn:uuid:", 9);

  cstore_match(&s, "+48600000001", &m);
  assert_int_equal(m.id, b);
  assert_string_equal(m.name, "ada example");
  assert_false(m.more);
  cstore_match(&s, "+48 600 000 009", &m);
  assert_int_equal(m.id, 0);

  /* Replaced from the revision Get gave; that revision is stale after */

  c = got;
  rev = got.revision;
  strlcpy(c.show_as, "Ada", sizeof(c.show_as));
  c.favourite = true;
  assert_int_equal(cst_put(&s, &c, 900), 0);
  assert_true(c.revision > rev);
  assert_string_equal(c.uid, got.uid);
  assert_int_equal(cst_list(&s, ids, 8), 3);
  assert_int_equal(ids[0], b);
  assert_int_equal(ids[1], z);

  c = got;
  strlcpy(c.show_as, "Stale", sizeof(c.show_as));
  assert_int_equal(cst_put(&s, &c, 5000), -ESTALE);
  c.id = 999;
  assert_int_equal(cst_put(&s, &c, 5000), -ENOENT);

  assert_int_equal(cst_delete(&s, a), 0);
  assert_int_equal(cst_delete(&s, a), -ENOENT);
  assert_int_equal(cst_get(&s, a, &got), -ENOENT);
  cstore_free(&s);

  /* Again from the files: the same, and a's id not given again */

  cst_open(&s, "48", 1000);
  assert_int_equal(s.rebuilt, 0);
  assert_int_equal(cst_list(&s, ids, 8), 2);
  assert_int_equal(ids[0], b);
  assert_int_equal(ids[1], z);
  assert_int_equal(cst_get(&s, b, &got), 0);
  assert_string_equal(got.show_as, "Ada");
  cstore_match(&s, "600000002", &m);
  assert_int_equal(m.id, z);
  assert_true(cst_add(&s, "Nowy", "601 000 000", false) > z);
  assert_int_equal(cst_delete(&s, 4), 0);
  cstore_free(&s);

  cst_open(&s, "48", 1000);
  assert_int_equal(cst_add(&s, "Nowszy", NULL, false), 5);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_cursor
 *
 * Description:
 *   Forty contacts in pages of 16: none skipped or repeated, even when
 *   the row a page ended on is deleted before the next page, and one is
 *   added before it.
 *
 ****************************************************************************/

static void test_cstore_cursor(void **state)
{
  static pnut_contacts_page_t page;
  pnut_contacts_list_request_t in;
  struct cstore_s s;
  char name[16];
  uint32_t seen = 0;
  uint32_t i;

  cst_open(&s, "", 1000);
  for (i = 0; i < 40; i++)
    {
      snprintf(name, sizeof(name), "Person %02u", (unsigned)i);
      cst_add(&s, name, NULL, false);
    }

  memset(&in, 0, sizeof(in));
  cstore_list(&s, &in, &page);
  assert_int_equal(page.rows_count, 16);
  assert_true(page.more);
  assert_int_equal(page.count, 40);
  assert_string_equal(page.rows[15].name, "Person 15");

  in.after           = page.rows[15].id;
  in.after_favourite = page.rows[15].favourite;
  strlcpy(in.after_name, page.rows[15].name, sizeof(in.after_name));
  assert_int_equal(cst_delete(&s, page.rows[15].id), 0);
  cst_add(&s, "Person 00a", NULL, false);

  cstore_list(&s, &in, &page);
  assert_int_equal(page.rows_count, 16);
  assert_string_equal(page.rows[0].name, "Person 16");
  for (seen = 32; page.more; seen += page.rows_count)
    {
      in.after = page.rows[page.rows_count - 1].id;
      strlcpy(in.after_name, page.rows[page.rows_count - 1].name,
              sizeof(in.after_name));
      cstore_list(&s, &in, &page);
    }

  assert_int_equal(seen, 40);
  assert_string_equal(page.rows[page.rows_count - 1].name, "Person 39");
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_match_more
 *
 * Description:
 *   Two contacts with one number: the first by name, and more; a short
 *   number matches only itself.
 *
 ****************************************************************************/

static void test_cstore_match_more(void **state)
{
  struct cstore_s s;
  pnut_contacts_match_t m;
  uint32_t b;

  cst_open(&s, "48", 1000);
  cst_add(&s, "Tata", "+48 600 000 010", true);
  b = cst_add(&s, "Biuro", "0048600000010", false);
  cst_add(&s, "Alarm", "112", false);

  cstore_match(&s, "600000010", &m);
  assert_int_equal(m.id, b);
  assert_string_equal(m.name, "Biuro");
  assert_true(m.more);

  cstore_match(&s, "112", &m);
  assert_string_equal(m.name, "Alarm");
  assert_false(m.more);
  cstore_match(&s, "000000112", &m);
  assert_int_equal(m.id, 0);
  cstore_match(&s, "", &m);
  assert_int_equal(m.id, 0);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_match_part
 *
 * Description:
 *   Dial's rows: the contacts whose numbers hold the digits typed, in the
 *   list's order, each with the number that holds them, the default
 *   first, read from its file when it is another; + or 00 and the home
 *   country's code dropped; anywhere in the last 9 digits, a leading 0
 *   kept; 9 digits or more as Match; nothing yet for no digit, a prefix
 *   or part of the home country's code.  The same after a restart.
 *
 ****************************************************************************/

static void test_cstore_match_part(void **state)
{
  static FAR const char *const nothing[] =
  {
    "", "+", "+4", "+48", "00", "004", "0048", "abc"
  };

  FAR const pnut_contacts_page_t *p;
  pnut_contacts_contact_t c;
  struct cstore_s s;
  uint32_t mama;
  uint32_t ada;
  uint32_t bolek;
  uint32_t zenon;
  uint32_t alarm;
  size_t i;
  int run;

  cst_open(&s, "48", 1000);
  mama = cst_add(&s, "Mama", "600 000 002", true);
  ada  = cst_add(&s, "Ada", "+48 601 234 567", false);
  cst_contact(&c, "Bolek", "22 100 00 01", false);
  c.numbers_count = 2;
  strlcpy(c.numbers[1].number, "+48 609 876 543",
          sizeof(c.numbers[1].number));
  assert_int_equal(cst_put(&s, &c, 1000), 0);
  bolek = c.id;
  zenon = cst_add(&s, "Zenon", "099 888 777", false);
  alarm = cst_add(&s, "Alarm", "112", false);

  for (run = 0; run < 2; run++)
    {
      p = cst_part(&s, "60", NULL);
      assert_int_equal(p->count, 3);
      assert_int_equal(p->rows_count, 3);
      assert_false(p->more);
      assert_int_equal(p->rows[0].id, mama);
      assert_true(p->rows[0].favourite);
      assert_string_equal(p->rows[0].name, "Mama");
      assert_string_equal(p->rows[0].number, "600 000 002");
      assert_int_equal(p->rows[1].id, ada);
      assert_string_equal(p->rows[1].number, "+48 601 234 567");
      assert_int_equal(p->rows[2].id, bolek);
      assert_string_equal(p->rows[2].name, "Bolek");
      assert_string_equal(p->rows[2].number, "+48 609 876 543");

      assert_int_equal(cst_part(&s, "+48 60", NULL)->count, 3);
      assert_int_equal(cst_part(&s, "0048 60", NULL)->count, 3);

      p = cst_part(&s, "9876", NULL);
      assert_int_equal(p->rows_count, 1);
      assert_int_equal(p->rows[0].id, bolek);
      assert_string_equal(p->rows[0].number, "+48 609 876 543");

      p = cst_part(&s, "221", NULL);
      assert_int_equal(p->rows_count, 1);
      assert_string_equal(p->rows[0].number, "22 100 00 01");

      p = cst_part(&s, "0998", NULL);
      assert_int_equal(p->rows_count, 1);
      assert_int_equal(p->rows[0].id, zenon);

      p = cst_part(&s, "11", NULL);
      assert_int_equal(p->rows_count, 1);
      assert_int_equal(p->rows[0].id, alarm);
      assert_string_equal(p->rows[0].number, "112");

      p = cst_part(&s, "48601234567", NULL);
      assert_int_equal(p->rows_count, 1);
      assert_int_equal(p->rows[0].id, ada);
      assert_int_equal(cst_part(&s, "601 234 567", NULL)->count, 1);
      assert_int_equal(cst_part(&s, "601 234 568", NULL)->count, 0);

      for (i = 0; i < sizeof(nothing) / sizeof(nothing[0]); i++)
        {
          p = cst_part(&s, nothing[i], NULL);
          assert_int_equal(p->count, 0);
          assert_int_equal(p->rows_count, 0);
          assert_false(p->more);
        }

      cstore_free(&s);
      cst_open(&s, "48", 1000);
    }

  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_match_part_pages
 *
 * Description:
 *   Twenty contacts of forty hold the digits: pages of 16 from the list's
 *   cursor, none skipped or repeated.
 *
 ****************************************************************************/

static void test_cstore_match_part_pages(void **state)
{
  FAR const pnut_contacts_page_t *p;
  pnut_contacts_row_t last;
  struct cstore_s s;
  char name[16];
  char number[16];
  uint32_t i;

  cst_open(&s, "", 1000);
  for (i = 0; i < 40; i++)
    {
      snprintf(name, sizeof(name), "Person %02u", (unsigned)i);
      snprintf(number, sizeof(number), "%c0000%04u", i % 2 ? '7' : '6',
               (unsigned)i);
      cst_add(&s, name, number, false);
    }

  p = cst_part(&s, "60000", NULL);
  assert_int_equal(p->count, 20);
  assert_int_equal(p->rows_count, 16);
  assert_true(p->more);
  assert_string_equal(p->rows[0].name, "Person 00");
  assert_string_equal(p->rows[15].name, "Person 30");
  assert_string_equal(p->rows[15].number, "600000030");

  last = p->rows[15];
  p = cst_part(&s, "60000", &last);
  assert_int_equal(p->count, 20);
  assert_int_equal(p->rows_count, 4);
  assert_false(p->more);
  assert_string_equal(p->rows[0].name, "Person 32");
  assert_string_equal(p->rows[3].name, "Person 38");
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_full
 *
 * Description:
 *   No more contacts than the limit; one deleted makes room.
 *
 ****************************************************************************/

static void test_cstore_full(void **state)
{
  pnut_contacts_contact_t c;
  struct cstore_s s;
  uint32_t a;

  cst_open(&s, "", 2);
  a = cst_add(&s, "Jeden", NULL, false);
  cst_add(&s, "Dwa", NULL, false);
  cst_contact(&c, "Trzy", NULL, false);
  assert_int_equal(cst_put(&s, &c, 1000), -ENOSPC);
  assert_int_equal(cst_delete(&s, a), 0);
  assert_int_equal(cst_put(&s, &c, 1000), 0);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_rebuild
 *
 * Description:
 *   An index missing (a change cut short), one damaged, and all of them
 *   made for another country: each made again from the folders' files,
 *   with the same contacts; a file a change left half done removed.
 *
 ****************************************************************************/

static void test_cstore_rebuild(void **state)
{
  pnut_contacts_match_t m;
  struct cstore_s s;
  char path[128];
  uint32_t ids[8];
  uint32_t a;
  uint32_t b;
  int fd;

  cst_open(&s, "", 1000);
  a = cst_add(&s, "Jeden", "+48 600 000 001", false);
  b = cst_add(&s, "Dwa", "+48 600 000 002", false);
  cstore_free(&s);

  snprintf(path, sizeof(path), "%s/%02u/index", g_dir, (unsigned)a % 32);
  assert_int_equal(unlink(path), 0);
  snprintf(path, sizeof(path), "%s/%02u/index", g_dir, (unsigned)b % 32);
  fd = open(path, O_WRONLY | O_TRUNC);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\x05\x00junkjunk", 10), 10);
  close(fd);
  snprintf(path, sizeof(path), "%s/%02u/%08x.new", g_dir, (unsigned)b % 32,
           (unsigned)b);
  fd = open(path, O_WRONLY | O_CREAT, 0600);
  assert_true(fd >= 0);
  close(fd);

  cst_open(&s, "", 1000);
  assert_int_equal(s.rebuilt, 2);
  assert_int_equal(cst_list(&s, ids, 8), 2);
  assert_int_equal(ids[0], b);
  assert_int_equal(ids[1], a);
  assert_int_not_equal(access(path, F_OK), 0);
  cstore_match(&s, "600000002", &m);
  assert_int_equal(m.id, b);
  cstore_free(&s);

  /* Made again, they are read as they are */

  cst_open(&s, "", 1000);
  assert_int_equal(s.rebuilt, 0);
  cstore_free(&s);

  /* The home country known: every index made again for it */

  cst_open(&s, "48", 1000);
  assert_int_equal(s.rebuilt, CSTORE_FOLDERS);
  assert_int_equal(s.count, 2);
  cstore_match(&s, "600 000 001", &m);
  assert_int_equal(m.id, a);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_bad_key
 *
 * Description:
 *   An index whose frames are whole but whose key no number can give (a
 *   short key of 9 digits or more) is made again from the folder's files,
 *   and the digits typed in Dial still find the contact.
 *
 ****************************************************************************/

static void test_cstore_bad_key(void **state)
{
  static const uint32_t bad[] =
  {
    0xffffffffu, 1900000000u
  };

  pnut_contacts_index_record_t rec;
  FAR const pnut_contacts_page_t *p;
  struct cstore_s s;
  uint8_t buf[PNUT_CONTACTS_INDEX_RECORD_SIZE + CSTORE_FRAME_EXTRA];
  char path[128];
  uint32_t id;
  size_t i;
  int fd;
  int n;

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      cst_clean();
      cst_open(&s, "48", 1000);
      id = cst_add(&s, "Jeden", "600 000 001", false);
      cstore_free(&s);

      snprintf(path, sizeof(path), "%s/%02u/index", g_dir,
               (unsigned)id % 32);
      fd = open(path, O_WRONLY | O_TRUNC);
      assert_true(fd >= 0);

      memset(&rec, 0, sizeof(rec));
      rec.which_kind = PNUT_CONTACTS_INDEX_RECORD_HEAD_TAG;
      rec.kind.head.version = CSTORE_VERSION;
      strlcpy(rec.kind.head.country, "48", sizeof(rec.kind.head.country));
      n = cstore_frame(PNUT_CONTACTS_INDEX_RECORD_FIELDS, &rec, buf,
                       sizeof(buf));
      assert_true(n > 0);
      assert_int_equal(write(fd, buf, n), n);

      memset(&rec, 0, sizeof(rec));
      rec.which_kind = PNUT_CONTACTS_INDEX_RECORD_ENTRY_TAG;
      rec.kind.entry.id         = id;
      rec.kind.entry.keys_count = 1;
      rec.kind.entry.keys[0]    = bad[i];
      strlcpy(rec.kind.entry.name, "Jeden", sizeof(rec.kind.entry.name));
      strlcpy(rec.kind.entry.number, "600 000 001",
              sizeof(rec.kind.entry.number));
      n = cstore_frame(PNUT_CONTACTS_INDEX_RECORD_FIELDS, &rec, buf,
                       sizeof(buf));
      assert_true(n > 0);
      assert_int_equal(write(fd, buf, n), n);
      close(fd);

      cst_open(&s, "48", 1000);
      assert_int_equal(s.rebuilt, 1);
      assert_int_equal(s.count, 1);
      p = cst_part(&s, "600", NULL);
      assert_int_equal(p->count, 1);
      assert_int_equal(p->rows[0].id, id);
      cstore_free(&s);
    }
}

/****************************************************************************
 * Name: test_cstore_nodes
 *
 * Description:
 *   Nodes on three meshes kept, each by its mesh and its id: MeshCore's in
 *   small letters however it was given, another mesh's as it is.  Matched
 *   whole, by a key in any letters; a part of a key, the same id on
 *   another mesh, and a name, a node's or Show as, are nobody's.  The
 *   same after a restart, and not once deleted.
 *
 ****************************************************************************/

static void test_cstore_nodes(void **state)
{
  static pnut_contacts_contact_t c;
  static pnut_contacts_contact_t got;
  struct cstore_s s;
  pnut_contacts_match_t m;
  char capitals[PNUT_NODE_ID_MAX];
  char name[CSTORE_NAME_MAX];
  uint32_t rowan;
  uint32_t ilse;
  size_t i;
  int run;

  strcpy(capitals, KEY_ROWAN);
  for (i = 0; i < strlen(capitals); i++)
    {
      capitals[i] = capitals[i] >= 'a' ? capitals[i] - 'a' + 'A' :
                                         capitals[i];
    }

  cst_open(&s, "48", 1000);
  cst_contact(&c, "Rowan", "+1 000 555 0107", false);
  cst_node(&c, MC, capitals);
  cst_node(&c, OTHER, "Node-0A1b");
  assert_int_equal(cst_put(&s, &c, 1000), 0);
  rowan = c.id;
  cst_contact(&c, "Ilse", NULL, true);
  cst_node(&c, MC, KEY_ILSE);
  assert_int_equal(cst_put(&s, &c, 1000), 0);
  ilse = c.id;
  cst_add(&s, "Ola", "600 000 001", false);

  for (run = 0; run < 2; run++)
    {
      assert_int_equal(cst_get(&s, rowan, &got), 0);
      assert_int_equal(got.nodes_count, 2);
      assert_string_equal(got.nodes[0].mesh, MC);
      assert_string_equal(got.nodes[0].id, KEY_ROWAN);
      assert_string_equal(got.nodes[1].mesh, OTHER);
      assert_string_equal(got.nodes[1].id, "Node-0A1b");

      assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 1);
      assert_int_equal(m.id, rowan);
      assert_string_equal(m.name, "Rowan");
      assert_false(m.more);
      assert_int_equal(cst_whose(&s, MC, capitals, &m), 1);
      assert_int_equal(m.id, rowan);
      assert_int_equal(cst_whose(&s, OTHER, "Node-0A1b", &m), 1);
      assert_int_equal(m.id, rowan);
      assert_int_equal(cst_whose(&s, MC, KEY_ILSE, &m), 1);
      assert_int_equal(m.id, ilse);

      /* Nobody's, without a file read */

      assert_int_equal(cst_whose(&s, MC, "c3d4", &m), 0);
      assert_int_equal(m.id, 0);
      assert_int_equal(cst_whose(&s, MC, &KEY_ROWAN[1], &m), 0);
      assert_int_equal(m.id, 0);
      assert_int_equal(cst_whose(&s, MT, KEY_ROWAN, &m), 0);
      assert_int_equal(m.id, 0);
      assert_int_equal(cst_whose(&s, OTHER, "node-0a1b", &m), 0);
      assert_int_equal(m.id, 0);
      assert_int_equal(cst_whose(&s, OTHER, "Node", &m), 0);
      assert_int_equal(m.id, 0);
      assert_int_equal(cst_whose(&s, MC, "Ilse", &m), 0);
      assert_int_equal(m.id, 0);
      assert_int_equal(cst_whose(&s, OTHER, "Rowan", &m), 0);
      assert_int_equal(m.id, 0);

      assert_int_equal(cst_whose(&s, "", KEY_ROWAN, &m), -EINVAL);
      assert_int_equal(cst_whose(&s, MC, "", &m), -EINVAL);

      cstore_free(&s);
      cst_open(&s, "48", 1000);
      assert_int_equal(s.rebuilt, 0);
    }

  assert_int_equal(cst_delete(&s, ilse), 0);
  assert_int_equal(cst_whose(&s, MC, KEY_ILSE, &m), 0);
  assert_int_equal(m.id, 0);

  /* A contact's node taken off it is nobody's either */

  got.nodes_count = 1;
  assert_int_equal(cst_put(&s, &got, 2000), 0);
  assert_int_equal(cst_whose(&s, OTHER, "Node-0A1b", &m), 0);
  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 1);
  assert_int_equal(m.id, rowan);
  cstore_free(&s);

  /* A contact that is only a node is listed by its id, short */

  memset(&c, 0, sizeof(c));
  cst_node(&c, MC, KEY_ROWAN);
  assert_int_equal(cstore_check(&c), 0);
  cstore_name(&c, name, sizeof(name));
  assert_string_equal(name, "C3D4 0123 \xe2\x80\xa6 89AB");
}

/****************************************************************************
 * Name: test_cstore_nodes_more
 *
 * Description:
 *   Contacts that share a node: the first by name, favourites no earlier,
 *   and more.  One whose key in memory is a holder's, but that holds
 *   another node, is no holder: the files say, not the key.  A holder's
 *   file that cannot be read fails the match, which then says nobody of no
 *   one.
 *
 ****************************************************************************/

static void test_cstore_nodes_more(void **state)
{
  static FAR const char *const names[] =
  {
    "Zenon", "Ola", "Ada", "Rowan"
  };

  static pnut_contacts_contact_t c;
  struct cstore_s s;
  pnut_contacts_match_t m;
  uint32_t ids[4];
  uint32_t same;
  char path[128];
  size_t i;

  cst_open(&s, "48", 1000);
  for (i = 0; i < 4; i++)
    {
      cst_contact(&c, names[i], NULL, i == 0);
      cst_node(&c, MC, i < 3 ? KEY_ROWAN : KEY_ILSE);
      assert_int_equal(cst_put(&s, &c, 1000), 0);
      ids[i] = c.id;
    }

  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 3);
  assert_int_equal(m.id, ids[2]);
  assert_string_equal(m.name, "Ada");
  assert_true(m.more);

  /* Rowan's key in memory made Ada's: two keys that are the same */

  same = cstore_find(&s, ids[2])->nodes[0];
  ((FAR struct cstore_entry_s *)cstore_find(&s, ids[3]))->nodes[0] = same;
  assert_int_equal(cst_delete(&s, ids[0]), 0);
  assert_int_equal(cst_delete(&s, ids[1]), 0);
  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 2);
  assert_int_equal(m.id, ids[2]);
  assert_false(m.more);
  assert_int_equal(cst_delete(&s, ids[2]), 0);
  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 1);
  assert_int_equal(m.id, 0);

  snprintf(path, sizeof(path), "%02u/%08x", (unsigned)ids[3] % 32,
           (unsigned)ids[3]);
  cst_write(path, (FAR const uint8_t *)"\xff\xff", 2);
  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), -EIO);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_nodes_many
 *
 * Description:
 *   Nine contacts whose nodes have one key in memory, one more than are
 *   read.  Eight others' before the holder by name: the match fails, and
 *   does not say nobody.  One fewer, and the holder is found.  Nine that
 *   all hold the node: the first by name, and that there are more.
 *
 ****************************************************************************/

static void test_cstore_nodes_many(void **state)
{
  static pnut_contacts_contact_t c;
  struct cstore_s s;
  pnut_contacts_match_t m;
  uint32_t ids[9];
  uint32_t same;
  char name[16];
  int i;

  cst_open(&s, "48", 1000);
  for (i = 0; i < 9; i++)
    {
      snprintf(name, sizeof(name), "Ada %d", i);
      cst_contact(&c, name, NULL, false);
      cst_node(&c, MC, i == 8 ? KEY_ROWAN : KEY_ILSE);
      assert_int_equal(cst_put(&s, &c, 1000), 0);
      ids[i] = c.id;
    }

  same = cstore_find(&s, ids[8])->nodes[0];
  for (i = 0; i < 8; i++)
    {
      ((FAR struct cstore_entry_s *)cstore_find(&s, ids[i]))->nodes[0] =
        same;
    }

  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), -EOVERFLOW);
  assert_int_equal(cst_delete(&s, ids[3]), 0);
  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 8);
  assert_int_equal(m.id, ids[8]);
  assert_false(m.more);

  cst_contact(&c, "Ada 3", NULL, false);
  cst_node(&c, MC, KEY_ILSE);
  assert_int_equal(cst_put(&s, &c, 1000), 0);
  ids[3] = c.id;
  same = cstore_find(&s, ids[3])->nodes[0];
  for (i = 0; i < 9; i++)
    {
      ((FAR struct cstore_entry_s *)cstore_find(&s, ids[i]))->nodes[0] =
        same;
    }

  assert_int_equal(cst_whose(&s, MC, KEY_ILSE, &m), 8);
  assert_int_equal(m.id, ids[0]);
  assert_true(m.more);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_nodes_list
 *
 * Description:
 *   The contacts with a node alone, for who compares names: twenty of
 *   forty, in pages from the list's cursor, each with how many it has;
 *   the whole list says so too.
 *
 ****************************************************************************/

static void test_cstore_nodes_list(void **state)
{
  static pnut_contacts_page_t page;
  static pnut_contacts_contact_t c;
  pnut_contacts_list_request_t in;
  struct cstore_s s;
  char name[16];
  uint32_t i;

  cst_open(&s, "", 1000);
  for (i = 0; i < 40; i++)
    {
      snprintf(name, sizeof(name), "Person %02u", (unsigned)i);
      cst_contact(&c, name, NULL, false);
      if (i % 2 == 1)
        {
          cst_node(&c, OTHER, name);
          cst_node(&c, MC, KEY_ROWAN);
        }

      assert_int_equal(cst_put(&s, &c, 1000), 0);
    }

  memset(&in, 0, sizeof(in));
  cstore_list(&s, &in, &page);
  assert_int_equal(page.count, 40);
  assert_int_equal(page.rows[0].nodes, 0);
  assert_int_equal(page.rows[1].nodes, 2);

  in.nodes = true;
  cstore_list(&s, &in, &page);
  assert_int_equal(page.count, 20);
  assert_int_equal(page.rows_count, 16);
  assert_true(page.more);
  assert_string_equal(page.rows[0].name, "Person 01");
  assert_string_equal(page.rows[15].name, "Person 31");
  in.after = page.rows[15].id;
  strlcpy(in.after_name, page.rows[15].name, sizeof(in.after_name));
  cstore_list(&s, &in, &page);
  assert_int_equal(page.count, 20);
  assert_int_equal(page.rows_count, 4);
  assert_false(page.more);
  assert_string_equal(page.rows[0].name, "Person 33");
  assert_int_equal(page.rows[3].nodes, 2);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_nodes_refused
 *
 * Description:
 *   A node with no mesh, with no id, or whose id is not its mesh's, is not
 *   kept, in a new contact or in one that is there, and nothing changes: a
 *   refused new contact takes no id either.
 *
 ****************************************************************************/

static void test_cstore_nodes_refused(void **state)
{
  static FAR const char *const bad[][2] =
  {
    { "", KEY_ROWAN },
    { MC, "" },
    { MC, "C3D4" },
    { MC, "Rowan" },
    { MC, &KEY_ROWAN[1] },
  };

  static pnut_contacts_contact_t c;
  static pnut_contacts_contact_t got;
  struct cstore_s s;
  uint32_t id;
  size_t i;

  cst_open(&s, "48", 1000);
  id = cst_add(&s, "Ilse", NULL, false);
  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      cst_contact(&c, "Rowan", "+1 000 555 0107", false);
      cst_node(&c, bad[i][0], bad[i][1]);
      assert_int_equal(cst_put(&s, &c, 1000), -EINVAL);

      assert_int_equal(cst_get(&s, id, &c), 0);
      cst_node(&c, bad[i][0], bad[i][1]);
      strlcpy(c.last, "Changed", sizeof(c.last));
      assert_int_equal(cst_put(&s, &c, 2000), -EINVAL);
      assert_int_equal(cst_get(&s, id, &got), 0);
      assert_string_equal(got.last, "");
      assert_int_equal(got.nodes_count, 0);
    }

  assert_int_equal(s.count, 1);
  assert_int_equal(cst_add(&s, "Rowan", NULL, false), id + 1);
  cstore_free(&s);
  cst_open(&s, "48", 1000);
  assert_int_equal(s.count, 2);
  assert_int_equal(s.rebuilt, 0);
  cstore_free(&s);
}

/****************************************************************************
 * Name: test_cstore_older
 *
 * Description:
 *   A store an older image wrote, whose nodes had one of two meshes by a
 *   number: read as it is, its files left as they are, the meshes by their
 *   providers' ids, a key matched though it was kept in capitals; the
 *   index, of the format before, made again, once.  A part of a key kept
 *   then is shown and matches nothing, and does not keep its contact from
 *   being changed; the mesh is written as it is now then.
 *
 ****************************************************************************/

static void test_cstore_older(void **state)
{
  static pnut_contacts_contact_t c;
  struct cstore_s s;
  pnut_contacts_match_t m;
  FAR uint8_t *data;
  char path[128];
  uint32_t ids[4];
  size_t len;

  cst_open(&s, "48", 1000);
  cstore_free(&s);
  cst_write("01/00000001", g_old_rowan, sizeof(g_old_rowan));
  cst_write("01/index", g_old_index, sizeof(g_old_index));
  cst_write("02/00000002", g_old_ridge, sizeof(g_old_ridge));
  snprintf(path, sizeof(path), "%s/02/index", g_dir);
  assert_int_equal(unlink(path), 0);

  cst_open(&s, "48", 1000);
  assert_int_equal(s.rebuilt, 2);
  assert_int_equal(s.bad, 0);
  assert_int_equal(cst_list(&s, ids, 4), 2);
  assert_int_equal(ids[0], 1);
  assert_int_equal(ids[1], 2);
  assert_int_equal(cst_get(&s, 1, &c), 0);
  assert_string_equal(c.show_as, "Rowan");
  assert_string_equal(c.numbers[0].number, "+1 000 555 0107");
  assert_true(c.favourite);
  assert_int_equal(c.revision, 1000);
  assert_int_equal(c.nodes_count, 2);
  assert_string_equal(c.nodes[0].mesh, MC);
  assert_string_equal(c.nodes[0].id, KEY_ROWAN);
  assert_string_equal(c.nodes[1].mesh, MT);
  assert_string_equal(c.nodes[1].id, "node-0a1b");
  assert_int_equal(cst_whose(&s, MC, KEY_ROWAN, &m), 1);
  assert_int_equal(m.id, 1);
  assert_int_equal(cst_whose(&s, MT, "node-0a1b", &m), 1);
  assert_int_equal(m.id, 1);
  assert_int_equal(cst_whose(&s, MC, "2b91", &m), 0);
  assert_int_equal(m.id, 0);

  snprintf(path, sizeof(path), "%s/01/00000001", g_dir);
  assert_int_equal(cstore_read_file(path, &data, &len), 0);
  assert_int_equal(len, sizeof(g_old_rowan));
  assert_memory_equal(data, g_old_rowan, len);
  free(data);
  cstore_free(&s);

  /* The index made again is read as it is */

  cst_open(&s, "48", 1000);
  assert_int_equal(s.rebuilt, 0);
  assert_int_equal(cst_whose(&s, MT, "node-0a1b", &m), 1);
  assert_int_equal(m.id, 1);

  /* Both changed: their nodes the same after it */

  strlcpy(c.last, "Example", sizeof(c.last));
  assert_int_equal(cst_put(&s, &c, 3000), 0);
  assert_int_equal(cst_get(&s, 1, &c), 0);
  assert_string_equal(c.nodes[1].mesh, MT);
  assert_string_equal(c.nodes[1].id, "node-0a1b");
  assert_int_equal(cst_get(&s, 2, &c), 0);
  assert_string_equal(c.nodes[0].mesh, MC);
  assert_string_equal(c.nodes[0].id, "2b91");
  strlcpy(c.first, "Ridge", sizeof(c.first));
  assert_int_equal(cst_put(&s, &c, 3000), 0);
  assert_int_equal(cst_get(&s, 2, &c), 0);
  assert_string_equal(c.first, "Ridge");
  assert_string_equal(c.nodes[0].id, "2b91");

  /* ... but another part of a key is not taken in its place */

  strlcpy(c.nodes[0].id, "2b92", sizeof(c.nodes[0].id));
  assert_int_equal(cst_put(&s, &c, 4000), -EINVAL);
  cstore_free(&s);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_cstore_key),
    cmocka_unit_test(test_cstore_name_check),
    cmocka_unit_test_setup_teardown(test_cstore_life, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_cursor, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_match_more, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_match_part, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_match_part_pages,
                                    cst_setup, cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_full, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_bad_key, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_rebuild, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_nodes, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_nodes_more, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_nodes_many, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_nodes_list, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_nodes_refused, cst_setup,
                                    cst_teardown),
    cmocka_unit_test_setup_teardown(test_cstore_older, cst_setup,
                                    cst_teardown),
  };

  return cmocka_run_group_tests_name("contacts_store", tests, NULL, NULL);
}
