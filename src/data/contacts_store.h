/****************************************************************************
 * pnut-os/src/data/contacts_store.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_DATA_CONTACTS_STORE_H
#define __PNUT_OS_DATA_CONTACTS_STORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include <pb.h>

#include "pnut/contacts.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CSTORE_FOLDERS     32     /* Folders, by an id's last bits */
#define CSTORE_KEYS        8      /* A contact's numbers */
#define CSTORE_NODES       4      /* A contact's LoRa nodes */
#define CSTORE_DIGITS      9      /* Digits a number matches by */
#define CSTORE_PATH_MAX    128
#define CSTORE_DIR_MAX     96     /* The store's directory, at most */
#define CSTORE_COUNTRY_MAX 5
#define CSTORE_NAME_MAX    65
#define CSTORE_NUMBER_MAX  33
#define CSTORE_VERSION     2      /* The index's format: 1 had no
                                   * nodes' keys */
#define CSTORE_INDEX       "index"
#define CSTORE_NEXT        "next"
#define CSTORE_TEMP        ".new"

/* A frame: its length (2 bytes), the encoded record, its CRC-32 (4) */

#define CSTORE_FRAME_EXTRA 6

/* Files read for a node's Match, at most: each contact whose key for a
 * node is the one asked, in practice one that holds it
 */

#define CSTORE_HOLDERS     8

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A contact as memory keeps it, from its folder's index: what List and
 * Match need, without opening its file
 */

struct cstore_entry_s
{
  uint32_t id;
  bool favourite;
  uint8_t nkeys;
  uint8_t nnodes;
  uint32_t keys[CSTORE_KEYS];     /* Its numbers', cstore_key() */
  uint32_t nodes[CSTORE_NODES];   /* Its nodes', cstore_node_key() */
  char name[CSTORE_NAME_MAX];     /* As a row's, cstore_name() */
  char number[CSTORE_NUMBER_MAX]; /* The default, as typed */
};

/* The contacts (RFC 0038): a file for each, in 32 folders, an index for
 * each folder, and the next id.  Memory holds every contact's entry,
 * sorted as List gives them: favourites first, then by name, then id.
 */

struct cstore_s
{
  char dir[CSTORE_DIR_MAX];
  char country[CSTORE_COUNTRY_MAX];  /* The home country's calling code,
                                      * digits; empty when not known */
  FAR struct cstore_entry_s *entries;
  uint32_t count;
  uint32_t cap;
  uint32_t max;                   /* Contacts kept at most */
  uint32_t next;                  /* The next contact's id */
  uint32_t rebuilt;               /* Indexes made again at load */
  uint32_t bad;                   /* Files that could not be read */
};

/* A contact written, new or replaced, on a worker */

struct cstore_put_s
{
  char dir[CSTORE_DIR_MAX];
  char country[CSTORE_COUNTRY_MAX];
  pnut_contacts_contact_t contact;
  bool add;                       /* A new one: its uid made */
  uint32_t next;                  /* Its next id, written first */
  int64_t now;                    /* ms since 1970, for its revision */
  int64_t revision;               /* The one it was made from */
  int ret;                        /* -ENOENT gone; -ESTALE changed;
                                   * -EINVAL a node's id; any other, the
                                   * store's */
  struct cstore_entry_s entry;    /* Out: for memory */
};

/* A contact deleted, or read, on a worker */

struct cstore_del_s
{
  char dir[CSTORE_DIR_MAX];
  char country[CSTORE_COUNTRY_MAX];
  uint32_t id;
  int ret;
};

struct cstore_get_s
{
  char dir[CSTORE_DIR_MAX];
  uint32_t id;
  pnut_contacts_contact_t contact;
  int ret;                        /* -ENOENT gone; -EINVAL a damaged
                                   * file; any other, the store's too */
};

/* Whose a node is: the contacts that may hold it from memory, by its key,
 * their files read on a worker, since only a whole id is a match
 */

struct cstore_node_s
{
  char dir[CSTORE_DIR_MAX];
  pnut_contacts_node_t node;      /* As kept: pnut_node_id() */
  uint32_t ids[CSTORE_HOLDERS];   /* By name */
  uint8_t count;
  bool rest;                      /* More than those may hold it */
  pnut_contacts_match_t match;    /* Out */
  int ret;                        /* A file that could not be read; or the
                                   * rest might say otherwise */
};

/* A page of MatchPart: planned from memory on the loop; the rows held by
 * a number not their default given it from their files on a worker
 */

struct cstore_part_s
{
  char dir[CSTORE_DIR_MAX];
  char country[CSTORE_COUNTRY_MAX];
  char part[CSTORE_NUMBER_MAX];   /* The digits that count */
  size_t len;                     /* Of them */
  uint32_t whole;                 /* Their key, of 9 digits or more */
  uint32_t read;                  /* The rows read from files, a bit each */
  pnut_contacts_page_t page;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: cstore_key
 *
 * Description:
 *   A number's key (RFC 0038): its digits, an international prefix (+ or
 *   00) followed by the home country's code dropped, then the last 9.  A
 *   number of fewer digits keys as those digits alone, apart from any
 *   9-digit key.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a number with no digit.
 *
 ****************************************************************************/

int cstore_key(FAR const char *number, FAR const char *country,
               FAR uint32_t *key);

/****************************************************************************
 * Name: cstore_name
 *
 * Description:
 *   The name a list shows: Show as; else the first and last names; else
 *   the default number, the first email address, or the first node's id,
 *   written short.
 *
 ****************************************************************************/

void cstore_name(FAR const pnut_contacts_contact_t *contact,
                 FAR char *name, size_t size);

/****************************************************************************
 * Name: cstore_check
 *
 * Description:
 *   Whether a contact may be kept: something in it, a digit in each
 *   number, its default number among them, a mesh and an id for each node.
 *   Whether an id is one of its mesh's, the plan of a Put says, or, for a
 *   contact that is there, its run.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL.
 *
 ****************************************************************************/

int cstore_check(FAR const pnut_contacts_contact_t *contact);

/****************************************************************************
 * Name: cstore_entry
 ****************************************************************************/

void cstore_entry(FAR const pnut_contacts_contact_t *contact,
                  FAR const char *country,
                  FAR struct cstore_entry_s *entry);

/****************************************************************************
 * Name: cstore_init, cstore_free, cstore_move
 *
 * Description:
 *   A store, empty until loaded; given back; one loaded on a worker taken
 *   into the module's place.
 *
 ****************************************************************************/

void cstore_init(FAR struct cstore_s *store, FAR const char *dir,
                 FAR const char *country, uint32_t max);
void cstore_free(FAR struct cstore_s *store);
void cstore_move(FAR struct cstore_s *to, FAR struct cstore_s *from);

/****************************************************************************
 * Name: cstore_load
 *
 * Description:
 *   The store read, on a worker: each folder's index, or, missing, damaged
 *   or made for another country, the folder's files, and its index made
 *   again from them; files a change left half done removed.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value when the store's folders cannot be
 *   made, or memory runs out.
 *
 ****************************************************************************/

int cstore_load(FAR struct cstore_s *store);

/****************************************************************************
 * Name: cstore_find, cstore_list, cstore_match
 *
 * Description:
 *   From memory: a contact's entry, or NULL; a page of the list, after
 *   the row a request names; the contact a number is, the first by name
 *   of those that hold it.
 *
 ****************************************************************************/

FAR const struct cstore_entry_s *cstore_find(FAR const struct cstore_s *s,
                                             uint32_t id);
void cstore_list(FAR const struct cstore_s *store,
                 FAR const pnut_contacts_list_request_t *in,
                 FAR pnut_contacts_page_t *out);
void cstore_match(FAR const struct cstore_s *store, FAR const char *number,
                  FAR pnut_contacts_match_t *out);

/****************************************************************************
 * Name: cstore_plan_node, cstore_node_run
 *
 * Description:
 *   Whose a LoRa node is (RFC 0038's Match): the contact that holds that
 *   id on that mesh, whole; the first by name of several.  Planned from
 *   memory: with no contact that may hold it, or for an id that is not a
 *   whole one, match is nobody at once.  Else their files are read on a
 *   worker, CSTORE_HOLDERS of them at most: where they are not enough to
 *   tell, since other nodes have the same key in memory, the run fails
 *   with -EOVERFLOW, and says nobody of no one.
 *
 * Returned Value:
 *   plan: the files cstore_node_run() reads; zero, and match is the
 *   answer; -EINVAL for a node without a mesh or an id.
 *
 ****************************************************************************/

int cstore_plan_node(FAR const struct cstore_s *store,
                     FAR const pnut_contacts_node_t *node,
                     FAR struct cstore_node_s *work);
void cstore_node_run(FAR struct cstore_node_s *work);

/****************************************************************************
 * Name: cstore_plan_part, cstore_part_run
 *
 * Description:
 *   A page of the contacts whose numbers hold the digits typed (RFC
 *   0038's Match, for Dial): an international prefix and the home
 *   country's code dropped, 9 digits or more as cstore_match(), fewer
 *   anywhere in a key's digits; in the list's order, after the row a
 *   request names.  Planned from memory, the default number given when
 *   it holds them; another holding them read from its file on a worker,
 *   its row's number left empty when the file cannot be read (or memory
 *   for it runs out).
 *
 * Returned Value:
 *   plan: the rows cstore_part_run() reads; zero, and the page is whole.
 *
 ****************************************************************************/

int cstore_plan_part(FAR const struct cstore_s *store,
                     FAR const pnut_contacts_match_part_request_t *in,
                     FAR struct cstore_part_s *part);
void cstore_part_run(FAR struct cstore_part_s *part);

/****************************************************************************
 * Name: cstore_plan_put, cstore_put_run, cstore_put_commit
 *
 * Description:
 *   A contact put: checked and planned on the loop (a new one given its
 *   id), written on a worker, taken into memory on the loop.  Its nodes'
 *   ids are kept as pnut_node_id() gives them; one that is not its mesh's
 *   is refused, unless the contact holds it already: an older image kept
 *   any.  So a new contact's are checked by the plan, before it takes an
 *   id; one's that is there, on the worker, with its file.
 *
 * Returned Value:
 *   plan: zero (OK); -EINVAL as cstore_check(), or for a new contact's
 *   node; -ENOENT for no such contact; -ENOSPC when the store is full;
 *   -ENOMEM.
 *
 ****************************************************************************/

int cstore_plan_put(FAR struct cstore_s *store,
                    FAR const pnut_contacts_contact_t *contact,
                    int64_t now, FAR struct cstore_put_s *put);
void cstore_put_run(FAR struct cstore_put_s *put);
void cstore_put_commit(FAR struct cstore_s *store,
                       FAR const struct cstore_put_s *put);

/****************************************************************************
 * Name: cstore_plan_delete, cstore_delete_run, cstore_delete_commit
 ****************************************************************************/

int cstore_plan_delete(FAR struct cstore_s *store, uint32_t id,
                       FAR struct cstore_del_s *del);
void cstore_delete_run(FAR struct cstore_del_s *del);
void cstore_delete_commit(FAR struct cstore_s *store, uint32_t id);

/****************************************************************************
 * Name: cstore_plan_get, cstore_get_run
 ****************************************************************************/

int cstore_plan_get(FAR struct cstore_s *store, uint32_t id,
                    FAR struct cstore_get_s *get);
void cstore_get_run(FAR struct cstore_get_s *get);

/****************************************************************************
 * Name: cstore_frame, cstore_unframe
 *
 * Description:
 *   A record framed by its length and a CRC-32, for the index and the
 *   calls' files; and read back.
 *
 * Returned Value:
 *   frame: the frame's length; -E2BIG.  unframe: the frame's length;
 *   -EAGAIN for a frame cut short; -EINVAL for a damaged one.
 *
 ****************************************************************************/

int cstore_frame(FAR const pb_msgdesc_t *fields, FAR const void *msg,
                 FAR uint8_t *buf, size_t size);
int cstore_unframe(FAR const pb_msgdesc_t *fields, size_t max,
                   FAR const uint8_t *buf, size_t len, FAR void *msg);

/****************************************************************************
 * Name: cstore_read_file, cstore_write_file
 *
 * Description:
 *   A whole file into memory, which the caller frees; a whole file
 *   written beside the old one, then renamed over it.
 *
 ****************************************************************************/

int cstore_read_file(FAR const char *path, FAR uint8_t **datap,
                     FAR size_t *lenp);
int cstore_write_file(FAR const char *path, FAR const uint8_t *data,
                      size_t len);

#endif /* __PNUT_OS_DATA_CONTACTS_STORE_H */
