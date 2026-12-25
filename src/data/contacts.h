/****************************************************************************
 * pnut-os/src/data/contacts.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_DATA_CONTACTS_H
#define __PNUT_OS_DATA_CONTACTS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/service.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/contacts.pnut.h"
#include "pnut/contacts.topics.h"
#include "pnut/services.pnut.h"
#include "pnut/time.topics.h"

#include "contacts_calls.h"
#include "contacts_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CONTACTS_SERVICE   "contacts"

/* Who may (RFC 0038): a program that has the permission its request needs,
 * by the programs' table (RFC 0007), which Service states knows; no program
 * is named here.  Whose a number or a node is, and the contacts themselves;
 * the call history; every change.
 */

#define CONTACTS_READ      "contacts.read"
#define CONTACTS_HISTORY   "contacts.calls"
#define CONTACTS_WRITE     "contacts.write"

#define CONTACTS_MAX       1000   /* Contacts kept at most (RFC 0038) */
#define CONTACTS_QUEUE     8      /* Jobs waiting for the store */
#define CONTACTS_OWN       2      /* Of them, kept for Contacts' own */
#define CONTACTS_ASKS      4      /* Callers waiting to be told apart */
#define CONTACTS_RETRY     30000  /* ms before the store is read again,
                                   * when it could not be */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What the store is asked to do, by a caller or by Contacts itself */

enum contacts_kind_e
{
  CONTACTS_LIST,                  /* From memory, once it is read */
  CONTACTS_GET,
  CONTACTS_PUT,
  CONTACTS_DELETE,
  CONTACTS_MATCH,                 /* From memory; a node's from files */
  CONTACTS_CALLS,                 /* From memory */
  CONTACTS_FORGET,
  CONTACTS_CALL,                  /* A call ended: Contacts' own */
  CONTACTS_EXPIRE,                /* Calls past 90 days: Contacts' own */
  CONTACTS_MATCH_PART             /* From memory, and files at times */
};

/* The work a worker has: which part of the union is in use */

enum contacts_work_e
{
  CONTACTS_WORK_NONE = 0,
  CONTACTS_WORK_LOAD,
  CONTACTS_WORK_PUT,
  CONTACTS_WORK_DELETE,
  CONTACTS_WORK_GET,
  CONTACTS_WORK_ADD,              /* A call, or one forgotten */
  CONTACTS_WORK_CLEAR,            /* Calls' months removed */
  CONTACTS_WORK_PART,             /* MatchPart's numbers from files */
  CONTACTS_WORK_NODE              /* Match's: whose a node is */
};

struct contacts_s;

/* A job, waiting for its turn: one at a time */

struct contacts_job_s
{
  uint8_t kind;                   /* enum contacts_kind_e */
  bool answer;                    /* A caller waits for it */
  struct pnut_request_s req;
  union
    {
      pnut_contacts_list_request_t list;
      pnut_contacts_get_request_t get;
      pnut_contacts_contact_t put;
      pnut_contacts_delete_request_t del;
      pnut_contacts_match_request_t match;
      pnut_contacts_calls_request_t calls;
      pnut_contacts_forget_request_t forget;
      pnut_contacts_call_t call;  /* CALL's */
      pnut_contacts_match_part_request_t part;
    } in;
};

/* The store read at start, on a worker */

struct contacts_load_s
{
  struct cstore_s store;
  struct ccalls_s calls;
  int64_t cutoff;
  int ret;
};

/* A caller waiting for Service states to say who it is */

struct contacts_ask_s
{
  FAR struct contacts_s *contacts;
  bool used;
  struct contacts_job_s job;
};

/* A missed call, for Notifications to post as org.pnut.phone's, with the
 * contact's name (RFC 0038, the owner's choice of 2026-12-01)
 */

struct contacts_missed_s
{
  uint32_t call;
  uint32_t contact;               /* 0 for none */
  FAR const char *name;           /* The contact's; empty for none */
  FAR const char *number;         /* As it came; empty when hidden */
  int64_t began;                  /* Seconds since 1970, UTC */
};

typedef CODE void
  (*contacts_missed_t)(FAR void *arg, FAR const struct contacts_missed_s *m);

struct contacts_config_s
{
  FAR const char *dir;            /* The store's directory */
  FAR const char *country;        /* The home country's calling code, its
                                   * digits; empty or NULL when not known */
  uint32_t max;                   /* Contacts; 0 for CONTACTS_MAX */
  uint32_t calls;                 /* Calls; 0 for CCALLS_MAX */
  FAR const char *services;       /* Service states' service, or NULL to
                                   * let every caller in (tests) */
  contacts_missed_t missed;       /* Told of a missed call, or NULL */
  FAR void *missed_arg;
  uint32_t retry;                 /* ms; 0 for CONTACTS_RETRY */
};

struct contacts_s
{
  struct pnut_module_s module;    /* First: the library's */
  struct contacts_config_s config;

  /* The store, and the job a worker has */

  struct cstore_s store;
  struct ccalls_s calls;
  bool loaded;                    /* The files read */
  bool failed;                    /* and found unreadable */
  bool working;                   /* A worker has the job */
  bool stopped;
  bool clock_set;                 /* Time has set the clock (RFC 0028) */
  FAR struct pnut_timer_s *retry; /* Until the store is read again */
  uint8_t retries;
  struct contacts_job_s current;
  uint8_t work_kind;              /* enum contacts_work_e */
  union
    {
      struct contacts_load_s load;
      struct cstore_put_s put;
      struct cstore_del_s del;
      struct cstore_get_s get;
      struct ccalls_add_s add;
      struct ccalls_clear_s clear;
      struct cstore_part_s part;
      struct cstore_node_s node;
    } work;

  /* Jobs waiting */

  struct contacts_job_s queue[CONTACTS_QUEUE];
  uint8_t head;
  uint8_t count;

  /* Who calls */

  struct pnut_services_client_s services;
  bool services_open;
  struct contacts_ask_s asks[CONTACTS_ASKS];

  /* What it serves and announces; an answer built apart from the
   * server's own buffer
   */

  union
    {
      pnut_contacts_page_t page;
      pnut_contacts_calls_t calls;
      pnut_contacts_match_t match;
    } answer;
  struct pnut_contacts_server_s server;
  bool serving;
  FAR struct pnut_publisher_s *changes;
  struct pnut_time_change_reader_s time;
  bool timing;                    /* The time topic is read */
  uint32_t seq_contacts;
  uint32_t seq_calls;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: contacts_init
 *
 * Description:
 *   Contacts (RFC 0038), to add to the data program's loop.
 *
 ****************************************************************************/

void contacts_init(FAR struct contacts_s *contacts,
                   FAR const struct contacts_config_s *config);

/****************************************************************************
 * Name: contacts_deinit
 *
 * Description:
 *   Give back the store's memory, and what a job left when the program
 *   stopped while a worker had it: after pnut_loop_destroy().
 *
 ****************************************************************************/

void contacts_deinit(FAR struct contacts_s *contacts);

/****************************************************************************
 * Name: contacts_call
 *
 * Description:
 *   A call that ended, into the history, on the loop: its number as it
 *   came, direction, result, when it began and how long it lasted; its
 *   id and contact are Contacts' to give.  A missed call is told to the
 *   config's missed once it is on flash.  contacts_feed.c feeds it from
 *   Telephony's call topic and CallInfo (RFC 0030).
 *
 * Returned Value:
 *   Zero (OK); -EBUSY when the queue is full: the call is not kept.
 *
 ****************************************************************************/

int contacts_call(FAR struct contacts_s *contacts,
                  FAR const pnut_contacts_call_t *call);

/****************************************************************************
 * Name: contacts_permission
 *
 * Description:
 *   The permission a caller's request of a kind (enum contacts_kind_e)
 *   needs.
 *
 ****************************************************************************/

FAR const char *contacts_permission(uint8_t kind);

#endif /* __PNUT_OS_DATA_CONTACTS_H */
