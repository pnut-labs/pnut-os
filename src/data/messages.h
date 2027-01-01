/****************************************************************************
 * pnut-os/src/data/messages.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_DATA_MESSAGES_H
#define __PNUT_OS_DATA_MESSAGES_H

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

#include "pnut/messages.pnut.h"
#include "pnut/messages.topics.h"
#include "pnut/notifications.pnut.h"
#include "pnut/services.pnut.h"

#include "store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MESSAGES_SERVICE   "messages"
#define MESSAGES_UI        "ui"        /* The system UI's program */

/* The Messages app (RFC 0037): its service's name */

#define MESSAGES_APP       "org.pnut.messages"

/* The permissions a program has in the programs' table (messages.proto),
 * the first and the last before a transport's name
 */

#define MESSAGES_MAY_CARRY "messages.carry."
#define MESSAGES_MAY_READ  "messages.read"
#define MESSAGES_MAY_SEND  "messages.send."

#define MESSAGES_TRANSPORTS 8          /* Transports registered at once */
#define MESSAGES_TAG_MAX   3           /* A transport's tag, in letters */
#define MESSAGES_KNOWN     128         /* Peers remembered that have no
                                        * conversation (messages.proto,
                                        * Describe): 17 KB */

/* The reasons Messages fails a message with by itself (messages.proto) */

#define MESSAGES_TOO_LONG  "too-long"
#define MESSAGES_NO_KIND   "unsupported"
#define MESSAGES_BAD_TEXT  "bad-text"
#define MESSAGES_REMOVED   "transport removed"
#define MESSAGES_UNREAD    "the message cannot be read"

#define MESSAGES_ASKS      4           /* Callers waiting to be told apart */
#define MESSAGES_QUEUE     8           /* Jobs waiting for the store */
#define MESSAGES_ASIDE_TRIES 3         /* Loads failed before a segment that
                                        * cannot be read is set aside */
#define MESSAGES_RETRY     30000       /* ms before the store is read again,
                                        * when it could not be */
#define MESSAGES_PUSH_MS   200         /* A hand-over with no room, again */
#define MESSAGES_HAND_MS   10000       /* One that could not be planned, or
                                        * a write that failed, again */
#define MESSAGES_DUE       8           /* Notifications' calls waiting */
#define MESSAGES_NOTICES   16          /* Notifications keeps an app's 16
                                        * at most (D8): the re-sync posts
                                        * as many conversations, less the
                                        * notices up (R7, R20) */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What the store is asked to do, by a caller or by Messages itself */

enum messages_kind_e
{
  MESSAGES_LIST,                  /* A page of conversations, which needs
                                   * the files read, but no worker */
  MESSAGES_READ,                  /* A page of a conversation */
  MESSAGES_MARK_READ,
  MESSAGES_DELETE,                /* A message, or a whole conversation */
  MESSAGES_SEND,
  MESSAGES_DELIVER,               /* From a transport */
  MESSAGES_REGISTER,              /* A transport, which needs no store */
  MESSAGES_ROOM,                  /* Room made, over the limit */
  MESSAGES_COMPACT,               /* Deleted messages' segment rewritten */
  MESSAGES_LATEST,                /* A conversation's newest text read */
  MESSAGES_EMPTY,                 /* A conversation with no message gone */
  MESSAGES_HAND,                  /* A queued message to its transport:
                                   * read, written as sending, pushed */
  MESSAGES_REQUEUE,               /* One that could not be handed over,
                                   * queued again, or failed if unread */
  MESSAGES_REPORT,                /* A status, from its transport */
  MESSAGES_UNCONFIRM,             /* A message a transport had taken,
                                   * when its Take closed: not known to
                                   * be sent */
  MESSAGES_AGAIN,                 /* One that failed, sent again by hand */
  MESSAGES_DESCRIBE,              /* What a conversation is, from its
                                   * transport */
  MESSAGES_FAIL,                  /* A queued message, failed: its
                                   * transport went quiet, or for good */
  MESSAGES_CLOSE,                 /* A conversation closed, its transport
                                   * gone for good; or open again */
  MESSAGES_STRAY,                 /* A message queued in a closed
                                   * conversation, failed */
  MESSAGES_GONE                   /* A removed transport's place given
                                   * back, its removal answered */
};

/* The work a worker has: which part of the union is in use */

enum messages_work_e
{
  MESSAGES_WORK_NONE = 0,
  MESSAGES_WORK_LOAD,
  MESSAGES_WORK_WRITE,
  MESSAGES_WORK_READ,
  MESSAGES_WORK_REMOVE,
  MESSAGES_WORK_REWRITE
};

struct messages_s;

/* A call to Notifications, waiting: it found no room (8 in flight), or
 * Notifications was away and the re-sync cannot make up for it (a
 * conversation gone, a "Couldn't send" to post or take back).  About a
 * conversation, or the store's full (conversation 0, which none has).
 */

enum messages_due_e
{
  MESSAGES_DUE_NOTE,              /* Its notification in step */
  MESSAGES_DUE_FAILED,            /* "Couldn't send" posted */
  MESSAGES_DUE_UNFAIL,            /* "Couldn't send" taken back */
  MESSAGES_DUE_FULL,              /* "A message could not be kept" */
  MESSAGES_DUE_UNFULL             /* ... taken back */
};

struct messages_due_s
{
  uint64_t conversation;
  uint8_t what;                   /* enum messages_due_e */
  bool loud;                      /* NOTE's, FAILED's, FULL's: alerting
                                   * (never once it waited while
                                   * Notifications was away) */
  int64_t time;                   /* FAILED's: when the send failed, s */
};

/* A job for the store, waiting for its turn: the store does one at a
 * time, each planned once the last is committed
 */

struct messages_job_s
{
  uint8_t kind;                   /* enum messages_kind_e */
  bool answer;                    /* A caller waits for it */
  struct pnut_request_s req;
  char transport[65];             /* DELIVER's, HAND's, REPORT's */
  char program[64];               /* A transport's program, which sees its
                                   * own conversations alone; empty: all */
  bool at_once;                   /* SEND's: stored as sending, handed
                                   * over once written */
  bool refused;                   /* SEND's, AGAIN's: stored as failed, its
                                   * transport quiet */
  union
    {
      pnut_messages_page_request_t list;
      pnut_messages_read_request_t read;
      pnut_messages_mark_read_request_t mark_read;
      pnut_messages_delete_request_t delete;
      pnut_messages_send_request_t send;
      pnut_messages_register_request_t reg;
      pnut_messages_deliver_request_t deliver;
      pnut_messages_report_request_t report;
      pnut_messages_again_request_t again;
      pnut_messages_describe_request_t describe;
      uint64_t conversation;      /* LATEST and EMPTY */
      struct
        {
          uint64_t conversation;
          uint64_t message;
          uint8_t status;         /* REQUEUE's */
          char reason[65];        /* Its, for a failure */
        } hand;                   /* HAND and REQUEUE */
    } in;
};

/* Conversations to close, or to open again, one at a time */

enum messages_closing_e
{
  MESSAGES_CLOSING_NONE = 0,
  MESSAGES_CLOSING,
  MESSAGES_OPENING
};

/* A transport, as it described itself, and the connection it registered
 * on, which may carry others
 */

struct messages_transport_s
{
  bool used;
  bool removed;                   /* Gone for good: here until its queued
                                   * messages failed and its conversations
                                   * are closed, on flash */
  struct pnut_request_s remove;   /* Answered then */
  char program[64];               /* Its program's name */

  /* As it described itself, with its state as it told it */

  pnut_messages_transport_t about;
  struct pnut_endpoint_s from;
  FAR struct messages_s *messages;
  struct pnut_stream_s stream;    /* Its Take, while open */
  bool unconfirm;                 /* What it had taken is to be marked
                                   * not known to be sent */

  /* It went quiet, or for good: the messages queued then, before this id,
   * are to fail for this reason, whatever its state is meanwhile
   */

  bool failing;
  uint64_t fail_below;
  uint64_t fail_also;             /* One that was on its way to it, stored
                                   * as sending: it never left; 0 none */
  char fail_reason[65];
  uint8_t closing;                /* enum messages_closing_e */
};

/* What a transport said a peer is that has no conversation, for the one it
 * may get
 */

struct messages_known_s
{
  uint8_t transport;              /* Its place among the transports */
  char peer[65];
  pnut_messages_about_t about;
};

/* The store's files read at start, on a worker */

struct messages_load_s
{
  struct store_s store;
  int ret;
};

/* A caller waiting for Service states to say who it is */

struct messages_ask_s
{
  FAR struct messages_s *messages;
  bool used;
  struct messages_job_s job;
};

struct messages_config_s
{
  FAR const char *dir;            /* The store's directory */
  uint64_t limit;                 /* Its limit, in bytes */
  uint32_t segmax;                /* A segment's size at most */
  FAR const char *services;       /* Service states' service, or NULL to
                                   * let every caller in (tests) */
  uint32_t retry;                 /* ms before a broken store is read
                                   * again; 0 for MESSAGES_RETRY */
  uint32_t later;                 /* ms before a write that failed is tried
                                   * again; 0 for MESSAGES_HAND_MS */
  FAR const char *notifications;  /* Notifications' service, or NULL to
                                   * post none (tests) */
};

struct messages_s
{
  struct pnut_module_s module;    /* First: the library's */
  struct messages_config_s config;

  /* The store: its index, and the job a worker has */

  struct store_s store;
  bool loaded;                    /* The files read */
  bool failed;                    /* and found unreadable, or the index
                                   * short of what is on flash */
  bool working;                   /* A worker has the job */
  bool stopped;
  bool full;
  bool more;                      /* A page read has more after it */
  bool fresh;                     /* Read again, and no change made since:
                                   * a failure now is not the index's */
  bool room;                      /* Room to make, before any job */
  bool compact;                   /* A segment to compact, after it */
  bool hand;                      /* A transport takes: hand over */
  bool requeue;                   /* A status to put right: */
  bool requeue_held;              /* or one whose writing failed, again
                                   * with hand_later; hand-overs wait */
  bool upkeep_held;               /* msg_upkeep()'s write failed: again
                                   * with hand_later */
  bool stray;                     /* A closed conversation may have a
                                   * message queued */
  uint64_t requeue_msg;           /* the message's */
  uint8_t requeue_status;         /* QUEUED again, or FAILED */
  char requeue_reason[65];
  bool pushing;                   /* handing waits for room to go */
  char pushing_to[65];            /* to this transport */
  FAR struct pnut_timer_s *push;  /* Until it tries again */

  /* Until a hand-over that could not be planned is tried again */

  FAR struct pnut_timer_s *hand_later;
  FAR struct pnut_timer_s *retry; /* Until the store is read again */
  uint8_t retries;                /* Loads failed in a row */
  struct messages_job_s current;
  uint8_t work_kind;              /* enum messages_work_e */
  union
    {
      struct messages_load_s load;
      struct store_write_s write;
      struct store_read_s read;
      struct store_remove_s remove;
      struct store_rewrite_s rewrite;
    } work;

  /* Jobs waiting */

  struct messages_job_s queue[MESSAGES_QUEUE];
  uint8_t head;
  uint8_t count;

  /* Who calls */

  /* Notifications for the Messages app (RFC 0029): one per conversation
   * with unread messages; loud while a delivery is announced; all posted
   * again quietly once both the store and Notifications are there
   */

  struct pnut_notifications_client_s notifs;
  bool notifs_open;
  bool notifs_synced;
  bool syncing;                   /* Bringing them in step, the oldest
                                   * first, as calls come back: past this
                                   * newest message's time and this
                                   * conversation */
  int64_t sync_stored;
  uint64_t sync_id;
  struct messages_due_s due[MESSAGES_DUE];  /* Sent first, as calls come
                                             * back */
  uint8_t ndue;
  bool loud;
  bool full_posted;               /* Full told, or it may be kept from
                                   * before: taken back once there is
                                   * room */
  bool full_maybe;                /* Only may be: told again quietly as
                                   * the store is found full */

  /* The conversations whose "Couldn't send" it posted (or is to post)
   * and has not taken back: the notices up, with the store's full
   */

  uint64_t failed_up[MESSAGES_NOTICES];
  uint8_t nfailed_up;

  struct pnut_services_client_s services;
  bool services_open;
  struct messages_ask_s asks[MESSAGES_ASKS];

  /* The transports, and the message being handed over */

  struct messages_transport_s transports[MESSAGES_TRANSPORTS];
  struct messages_known_s known[MESSAGES_KNOWN];  /* The one described
                                                   * longest ago first */
  uint8_t nknown;
  pnut_messages_queued_t handing;

  /* What it serves and announces; an answer built apart from the
   * server's own buffer, which the reply is encoded into
   */

  union
    {
      pnut_messages_page_t page;
      pnut_messages_conversations_t conversations;
      pnut_messages_transports_t transports;
    } answer;
  struct pnut_messages_server_s server;
  bool serving;
  FAR struct pnut_publisher_s *changes;
  pnut_messages_change_t change;  /* Too large for the loop's stack */
  uint32_t seq;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: messages_init
 *
 * Description:
 *   Messages (RFC 0029), to add to the data program's loop.
 *
 ****************************************************************************/

void messages_init(FAR struct messages_s *messages,
                   FAR const struct messages_config_s *config);

/****************************************************************************
 * Name: messages_deinit
 *
 * Description:
 *   Give back what a job left when the program stopped while a worker had
 *   it: after pnut_loop_destroy(), which waits for the job.
 *
 ****************************************************************************/

void messages_deinit(FAR struct messages_s *messages);

/* Whether a caller, named by Service states (its service's name, or a
 * developer's shell), may read, send and delete in every conversation: the
 * system UI, the Messages app, the developer's shell (RFC 0029, RFC 0037)
 */

bool messages_caller(FAR const char *name, bool shell);

/****************************************************************************
 * Name: messages_over
 *
 * Description:
 *   Whether a text is longer than a transport takes, counted as it says.
 *
 ****************************************************************************/

bool messages_over(FAR const pnut_messages_texts_t *texts,
                   FAR const char *text);

/****************************************************************************
 * Name: messages_clean
 *
 * Description:
 *   Whether a text is one for a transport that takes only clean ones, as
 *   MessagesTransport has it (messages.proto).
 *
 ****************************************************************************/

bool messages_clean(FAR const char *text);

#endif /* __PNUT_OS_DATA_MESSAGES_H */
