/****************************************************************************
 * pnut-os/tests/unit/test_messages.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Messages (RFC 0029) through its interface: messages sent, listed, read,
 * deleted, a conversation removed, the topic told, all of it the same
 * after a restart; a store with no room refusing more.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/language.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/notifications.pnut.h"

#include "messages.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct msgt_s;
typedef void (*msgt_step_t)(FAR struct msgt_s *t);

/* A call to the fake Notifications, as it came */

struct msgt_call_s
{
  bool post;                      /* Else a cancel */
  bool quiet;
  bool forget;                    /* A cancel's: the history's lines too */
  char channel[33];
  char group[65];
  char title[33];
  char text[65];
  int64_t time;
};

#define MSGT_CALLS 256

struct msgt_s
{
  FAR struct pnut_loop_s *loop;
  struct messages_s messages;
  struct pnut_module_s module;
  struct pnut_messages_client_s client;
  struct pnut_messages_client_s other;   /* A second connection */
  struct pnut_messages_change_reader_s changes;
  char dir[64];
  char store[80];
  uint64_t limit;
  uint32_t segmax;

  /* The script: each step asks, and its answer leads to the next */

  FAR const msgt_step_t *steps;
  int step;
  bool asked;

  /* What came back */

  int status;
  uint32_t code;
  pnut_messages_conversations_t convs;
  pnut_messages_page_t page;
  pnut_messages_sent_t sent;
  pnut_messages_delivered_t delivered;
  uint64_t a;                     /* The first conversation */
  uint64_t b;                     /* The second */
  uint64_t second;                /* A message of a */
  int changes_seen;
  pnut_messages_change_t change;
  int sends;

  /* Take: events (answers and items) a step waits for, and the items */

  int waits;
  uint16_t sno;
  int take_open;
  int take_end;
  int taken;
  pnut_messages_queued_t items[4];

  /* A fake Notifications: what Messages posted and took back */

  bool notify;
  bool serving;
  struct pnut_notifications_server_s nserver;
  int posts;
  int cancels;
  bool last_quiet;
  pnut_notification_t last_post;
  char last_cancel[65];
  struct msgt_call_s calls[MSGT_CALLS];   /* Each, the first ones */
  int ncalls;
  bool hold;                      /* Answers held, until let go */
  struct pnut_request_s held[16];
  bool held_post[16];
  int nheld;

  /* A loop of steps: where it is, the conversations and their newest */

  int k;
  uint64_t rs_convs[24];
  uint64_t rs_newest[24];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void msgt_clean(FAR const char *dir)
{
  char path[64 + 80 + 256 + 4];
  struct dirent *de;
  DIR *d;

  snprintf(path, sizeof(path), "%s/store", dir);
  d = opendir(path);
  if (d != NULL)
    {
      while ((de = readdir(d)) != NULL)
        {
          if (de->d_name[0] != '.' &&
              snprintf(path, sizeof(path), "%s/store/%s", dir, de->d_name) <
              (int)sizeof(path))
            {
              unlink(path);
            }
        }

      closedir(d);
      snprintf(path, sizeof(path), "%s/store", dir);
      rmdir(path);
    }

  snprintf(path, sizeof(path), "%s/topic.messages/last", dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.messages", dir);
  rmdir(path);
  rmdir(dir);
}

static void msgt_next(FAR struct msgt_s *t)
{
  t->step++;
  if (t->steps[t->step] == NULL)
    {
      pnut_loop_stop(t->loop, 0);
      return;
    }

  t->steps[t->step](t);
}

/* Answers: kept, and the script goes on */

static void msgt_got(FAR struct msgt_s *t, int status,
                     FAR const pnut_error_t *err)
{
  t->status = status;
  t->code   = err != NULL ? err->code : 0;
  if (t->waits > 1)
    {
      t->waits--;
      return;
    }

  t->waits = 0;
  msgt_next(t);
}

/* Take's items: kept; a step waiting for them goes on */

static void msgt_take_opened(FAR struct pnut_messages_client_s *client,
                             int status, FAR const pnut_error_t *err,
                             FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  /* Refused: the step waiting for an item goes on, to fail at once */

  t->take_open = status;
  if (status != PNUT_STATUS_OK && t->waits > 0)
    {
      t->waits = 0;
      msgt_next(t);
    }
}

static void msgt_taken(FAR struct pnut_messages_client_s *client,
                       int status, FAR const pnut_messages_queued_t *item,
                       FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  if (status != PNUT_STATUS_OK)
    {
      t->take_end = status;
      if (t->waits > 0)
        {
          t->waits = 0;
          msgt_next(t);
        }

      return;
    }

  t->items[t->taken % 4] = *item;
  t->taken++;
  if (t->waits > 1)
    {
      t->waits--;
    }
  else if (t->waits == 1)
    {
      t->waits = 0;
      msgt_next(t);
    }
}

static void msgt_convs_done(FAR struct pnut_messages_client_s *client,
                            int status,
                            FAR const pnut_messages_conversations_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  memset(&t->convs, 0, sizeof(t->convs));
  if (out != NULL)
    {
      t->convs = *out;
    }

  msgt_got(t, status, err);
}

static void msgt_read_done(FAR struct pnut_messages_client_s *client,
                           int status, FAR const pnut_messages_page_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  memset(&t->page, 0, sizeof(t->page));
  if (out != NULL)
    {
      t->page = *out;
    }

  msgt_got(t, status, err);
}

static void msgt_sent_done(FAR struct pnut_messages_client_s *client,
                           int status, FAR const pnut_messages_sent_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  memset(&t->sent, 0, sizeof(t->sent));
  if (out != NULL)
    {
      t->sent = *out;
    }

  msgt_got(t, status, err);
}

static void msgt_delivered_done(FAR struct pnut_messages_client_s *client,
                                int status,
                                FAR const pnut_messages_delivered_t *out,
                                FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  memset(&t->delivered, 0, sizeof(t->delivered));
  if (out != NULL)
    {
      t->delivered = *out;
    }

  msgt_got(t, status, err);
}

static void msgt_done(FAR struct pnut_messages_client_s *client,
                      int status, FAR const pnut_messages_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  msgt_got(arg, status, err);
}

/* Questions */

static void msgt_send(FAR struct msgt_s *t, FAR const char *peer,
                      FAR const char *text)
{
  pnut_messages_send_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.transport, "sms", sizeof(in.transport));
  strlcpy(in.peer, peer, sizeof(in.peer));
  strlcpy(in.text, text, sizeof(in.text));
  assert_int_equal(pnut_messages_send(&t->client, &in, 0, msgt_sent_done,
                                      t), 0);
}

static void msgt_register(FAR struct msgt_s *t,
                          FAR struct pnut_messages_client_s *client,
                          FAR const char *name)
{
  pnut_messages_register_request_t in;

  memset(&in, 0, sizeof(in));
  in.has_transport        = true;
  in.transport.has_direct = true;
  strlcpy(in.transport.name, name, sizeof(in.transport.name));
  strlcpy(in.transport.label, "Test", sizeof(in.transport.label));
  assert_int_equal(pnut_messages_register_transport(client, &in, 0,
                                                    msgt_done, t), 0);
}

static void msgt_deliver(FAR struct msgt_s *t,
                         FAR struct pnut_messages_client_s *client,
                         FAR const char *peer, FAR const char *text,
                         FAR const char *key)
{
  pnut_messages_deliver_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.peer, peer, sizeof(in.peer));
  strlcpy(in.text, text, sizeof(in.text));
  strlcpy(in.key, key, sizeof(in.key));
  in.sent = 1000;
  assert_int_equal(pnut_messages_deliver(client, &in, 0,
                                         msgt_delivered_done, t), 0);
}

static void msgt_report(FAR struct msgt_s *t,
                        FAR struct pnut_messages_client_s *client,
                        uint64_t message, int status, FAR const char *why)
{
  pnut_messages_report_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = t->a;
  in.message      = message;
  in.status       = status;
  strlcpy(in.reason, why, sizeof(in.reason));
  assert_int_equal(pnut_messages_report(client, &in, 0, msgt_done, t), 0);
}

static void msgt_convs(FAR struct msgt_s *t)
{
  pnut_messages_page_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_messages_conversations(&t->client, &in, 0,
                                               msgt_convs_done, t), 0);
}

static void msgt_read(FAR struct msgt_s *t, uint64_t conversation)
{
  pnut_messages_read_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  assert_int_equal(pnut_messages_read(&t->client, &in, 0, msgt_read_done,
                                      t), 0);
}

static void msgt_delete(FAR struct msgt_s *t, uint64_t conversation,
                        uint64_t message)
{
  pnut_messages_delete_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  in.message      = message;
  assert_int_equal(pnut_messages_delete(&t->client, &in, 0, msgt_done, t),
                   0);
}

static void msgt_later(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  msgt_next(arg);
}

/* A moment for Messages' own jobs after an answer: the newest text read
 * again
 */

static void msgt_wait(FAR struct msgt_s *t)
{
  assert_int_equal(pnut_timer_start(t->loop, 200, 0, msgt_later, t, NULL),
                   0);
}

/* The life: the steps of test_messages_life's first run */

static void life_send1(FAR struct msgt_s *t)
{
  msgt_send(t, "+1", "hello");
}

static void life_send2(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->sent.conversation;
  msgt_send(t, "+2", "other");
}

static void life_send3(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->b = t->sent.conversation;
  assert_true(t->a != t->b);
  msgt_send(t, "+1", "second");
}

static void life_list1(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->sent.conversation, t->a);
  t->second = t->sent.message;
  msgt_convs(t);
}

static void life_read1(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->convs.conversations_count, 2);
  assert_int_equal(t->convs.conversations[0].id, t->a);
  assert_int_equal(t->convs.conversations[0].count, 2);
  assert_string_equal(t->convs.conversations[0].latest, "second");
  assert_string_equal(t->convs.conversations[1].peer, "+2");
  msgt_read(t, t->a);
}

static void life_delete1(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.messages_count, 2);
  assert_false(t->page.more);
  assert_string_equal(t->page.messages[0].text, "second");
  assert_true(t->page.messages[0].out);
  assert_int_equal(t->page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_QUEUED);
  assert_string_equal(t->page.messages[1].text, "hello");
  msgt_delete(t, t->a, t->second);
}

static void life_wait1(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_wait(t);
}

static void life_list2(FAR struct msgt_s *t)
{
  msgt_convs(t);
}

static void life_remove(FAR struct msgt_s *t)
{
  /* The newest message now +2's; +1's newest text read again */

  assert_int_equal(t->convs.conversations_count, 2);
  assert_int_equal(t->convs.conversations[0].id, t->b);
  assert_int_equal(t->convs.conversations[1].count, 1);
  assert_string_equal(t->convs.conversations[1].latest, "hello");
  msgt_delete(t, t->b, 0);
}

static void life_list3(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_convs(t);
}

static void life_bad_read(FAR struct msgt_s *t)
{
  assert_int_equal(t->convs.conversations_count, 1);
  assert_int_equal(t->convs.conversations[0].id, t->a);
  msgt_read(t, 999);
}

static void life_bad_send(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_NOT_FOUND);
  msgt_send(t, "+3", "");
}

static void life_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_INVALID);
  msgt_next(t);
}

static const msgt_step_t g_life[] =
{
  life_send1, life_send2, life_send3, life_list1, life_read1,
  life_delete1, life_wait1, life_list2, life_remove, life_list3,
  life_bad_read, life_bad_send, life_end, NULL
};

/* After a restart: the same */

static void again_list(FAR struct msgt_s *t)
{
  msgt_convs(t);
}

static void again_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->convs.conversations_count, 1);
  assert_int_equal(t->convs.conversations[0].id, t->a);
  assert_int_equal(t->convs.conversations[0].count, 1);
  assert_string_equal(t->convs.conversations[0].latest, "hello");
  msgt_next(t);
}

static const msgt_step_t g_again[] =
{
  again_list, again_end, NULL
};

/* A transport: delivers once registered, on its connection alone, and a
 * key once
 */

static void tr_deliver0(FAR struct msgt_s *t)
{
  msgt_deliver(t, &t->client, "+5", "hi", "k1");
}

static void tr_register(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  msgt_register(t, &t->client, "test");
}

static void tr_deliver1(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_deliver(t, &t->client, "+5", "hi", "k1");
}

static void tr_deliver2(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_false(t->delivered.again);
  t->a      = t->delivered.conversation;
  t->second = t->delivered.message;
  msgt_deliver(t, &t->client, "+5", "hi", "k1");
}

static void tr_other(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_true(t->delivered.again);
  assert_int_equal(t->delivered.conversation, t->a);
  assert_int_equal(t->delivered.message, t->second);
  msgt_deliver(t, &t->other, "+5", "not mine to give", "k2");
}

static void tr_nopeer(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  msgt_deliver(t, &t->client, "", "no one's", "k3");
}

static void tr_nokey(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_INVALID);
  msgt_deliver(t, &t->client, "+5", "keyless", "");
}

static void tr_list(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_INVALID);
  msgt_convs(t);
}

static void tr_read(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->convs.conversations_count, 1);
  assert_string_equal(t->convs.conversations[0].transport, "test");
  assert_string_equal(t->convs.conversations[0].peer, "+5");
  assert_int_equal(t->convs.conversations[0].unread, 1);
  msgt_read(t, t->a);
}

static void tr_later(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.messages_count, 1);
  assert_string_equal(t->page.messages[0].text, "hi");
  assert_false(t->page.messages[0].out);
  assert_int_equal(t->page.messages[0].sent, 1000);
  assert_int_equal(t->page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_UNREAD);
  assert_int_equal(t->change.unread, 1);
  msgt_deliver(t, &t->client, "+5", "later", "k2");
}

/* Read up to the first, shown: the one come since stays unread */

static void tr_delivered(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_wait(t);                   /* The topic told */
}

static void tr_mark(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  assert_int_equal(t->change.unread, 2);
  memset(&in, 0, sizeof(in));
  in.conversation = t->a;
  in.upto         = t->second;
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void tr_marked(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_wait(t);
}

static void tr_unread(FAR struct msgt_s *t)
{
  assert_int_equal(t->change.unread, 1);
  msgt_delete(t, t->a, t->second);
}

/* Deleted, then delivered again, as after a reset before the transport
 * let go of it: not back
 */

static void tr_redeliver(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_deliver(t, &t->client, "+5", "hi", "k1");
}

static void tr_move(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_true(t->delivered.again);
  assert_int_equal(t->delivered.message, t->second);
  msgt_register(t, &t->other, "test");
}

/* Registered again on another connection, as by its program started
 * again: the new one delivers, the old one no longer
 */

static void tr_moved(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_deliver(t, &t->other, "+5", "from the new one", "k5");
}

static void tr_old(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_false(t->delivered.again);
  msgt_deliver(t, &t->client, "+5", "from the old one", "k6");
}

static void tr_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  msgt_next(t);
}

/* A text as long as one can be, read back in a page and as a
 * conversation's latest: the answers are built apart from the buffer
 * they are encoded into
 */

static char g_long[STORE_TEXT_MAX + 1];

static void long_send(FAR struct msgt_s *t)
{
  int i;

  for (i = 0; i < (int)sizeof(g_long) - 1; i++)
    {
      g_long[i] = (char)('a' + i % 26);
    }

  g_long[sizeof(g_long) - 1] = '\0';
  msgt_send(t, "+9", g_long);
}

static void long_read(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->sent.conversation;
  msgt_read(t, t->a);
}

static void long_list(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.messages_count, 1);
  assert_string_equal(t->page.messages[0].text, g_long);
  msgt_convs(t);
}

static void long_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->convs.conversations_count, 1);
  assert_int_equal(t->convs.conversations[0].id, t->a);
  assert_int_equal(strlen(t->convs.conversations[0].latest),
                   sizeof(t->convs.conversations[0].latest) - 1);
  assert_true(strncmp(t->convs.conversations[0].latest, g_long,
                      strlen(t->convs.conversations[0].latest)) == 0);
  msgt_next(t);
}

static const msgt_step_t g_long_steps[] =
{
  long_send, long_read, long_list, long_end, NULL
};

static const msgt_step_t g_transport[] =
{
  tr_deliver0, tr_register, tr_deliver1, tr_deliver2, tr_other, tr_nopeer,
  tr_nokey, tr_list, tr_read, tr_later, tr_delivered, tr_mark, tr_marked,
  tr_unread, tr_redeliver, tr_move, tr_moved, tr_old, tr_end, NULL
};

/* After a restart: registered anew, the same key still known */

static void tr_again_register(FAR struct msgt_s *t)
{
  msgt_register(t, &t->client, "test");
}

static void tr_again_deliver(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_deliver(t, &t->client, "+5", "hi", "k1");
}

static void tr_again_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_true(t->delivered.again);
  assert_int_equal(t->delivered.conversation, t->a);
  assert_int_equal(t->delivered.message, t->second);
  msgt_next(t);
}

static const msgt_step_t g_transport_again[] =
{
  tr_again_register, tr_again_deliver, tr_again_end, NULL
};

/* Take: the queue handed over oldest first, as credit comes; statuses
 * reported; a send taken at once
 */

static void tk_reg(FAR struct msgt_s *t)
{
  t->take_open = -1;
  t->take_end  = -1;
  msgt_register(t, &t->client, "sms");
}

static void tk_send1(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_send(t, "+7", "first");
}

static void tk_take(FAR struct msgt_s *t)
{
  pnut_messages_take_request_t in;

  assert_int_equal(t->status, PNUT_STATUS_OK);
  memset(&in, 0, sizeof(in));
  t->waits = 1;
  assert_int_equal(pnut_messages_take(&t->client, &in, 1, 0,
                                      msgt_take_opened, msgt_taken, t,
                                      &t->sno), 0);
}

static void tk_got1(FAR struct msgt_s *t)
{
  assert_int_equal(t->take_open, PNUT_STATUS_OK);
  assert_int_equal(t->taken, 1);
  assert_string_equal(t->items[0].text, "first");
  assert_string_equal(t->items[0].peer, "+7");
  t->a      = t->items[0].conversation;
  t->second = t->items[0].message;
  msgt_send(t, "+7", "second");
}

static void tk_nocredit(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_wait(t);
}

static void tk_credit(FAR struct msgt_s *t)
{
  assert_int_equal(t->taken, 1);  /* No credit, nothing handed over */
  t->waits = 1;
  assert_int_equal(pnut_messages_take_credit(&t->client, t->sno, 1), 0);
}

static void tk_got2(FAR struct msgt_s *t)
{
  assert_string_equal(t->items[1].text, "second");
  msgt_report(t, &t->client, t->second, PNUT_MESSAGES_MESSAGE_STATUS_SENT,
              "");
}

static void tk_rep2(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_report(t, &t->client, t->items[1].message,
              PNUT_MESSAGES_MESSAGE_STATUS_FAILED, "no network");
}

static void tk_rep_bad(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_report(t, &t->client, 999, PNUT_MESSAGES_MESSAGE_STATUS_SENT, "");
}

static void tk_rep_other(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
  msgt_report(t, &t->other, t->second, PNUT_MESSAGES_MESSAGE_STATUS_SENT,
              "");
}

static void tk_read(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  msgt_read(t, t->a);
}

static void tk_atonce(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.messages_count, 2);
  assert_string_equal(t->page.messages[0].text, "second");
  assert_int_equal(t->page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_FAILED);
  assert_string_equal(t->page.messages[0].reason, "no network");
  assert_int_equal(t->page.messages[1].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT);

  /* Credit, nothing queued: a send goes at once, answered and handed
   * over
   */

  assert_int_equal(pnut_messages_take_credit(&t->client, t->sno, 1), 0);
  t->waits = 2;
  msgt_send(t, "+7", "third");
}

static void tk_check(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->taken, 3);
  assert_string_equal(t->items[2].text, "third");
  msgt_read(t, t->a);
}

static void tk_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_string_equal(t->page.messages[0].text, "third");
  assert_int_equal(t->page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENDING);
  assert_int_equal(t->take_end, -1);

  /* The transport's Take closes, as when its program restarts: what it
   * had taken is not known to be sent
   */

  assert_int_equal(pnut_messages_take_cancel(&t->client, t->sno), 0);
  msgt_wait(t);
}

static void tk_closed_read(FAR struct msgt_s *t)
{
  msgt_read(t, t->a);
}

static void tk_closed(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_string_equal(t->page.messages[0].text, "third");
  assert_int_equal(t->page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED);
  assert_int_equal(t->page.messages[1].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_FAILED);
  msgt_next(t);
}

static const msgt_step_t g_take[] =
{
  tk_reg, tk_send1, tk_take, tk_got1, tk_nocredit, tk_credit, tk_got2,
  tk_rep2, tk_rep_bad, tk_rep_other, tk_read, tk_atonce, tk_check, tk_end,
  tk_closed_read, tk_closed, NULL
};

/* After a restart: the one left sending is not known to be sent */

static void tk_again_read(FAR struct msgt_s *t)
{
  msgt_read(t, t->a);
}

static void tk_again_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_string_equal(t->page.messages[0].text, "third");
  assert_int_equal(t->page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED);
  msgt_next(t);
}

static const msgt_step_t g_take_again[] =
{
  tk_again_read, tk_again_end, NULL
};

/* A store too small for unread messages, which never go to make room:
 * a delivery refused once it is full, and a key stored already answered
 * all the same
 */

static void dfull_register(FAR struct msgt_s *t)
{
  msgt_register(t, &t->client, "test");
}

static void dfull_deliver(FAR struct msgt_s *t)
{
  char key[16];

  if (t->sends > 0 && t->status != PNUT_STATUS_OK)
    {
      msgt_next(t);
      return;
    }

  if (t->sends == 1)
    {
      t->a      = t->delivered.conversation;
      t->second = t->delivered.message;
    }

  snprintf(key, sizeof(key), "k%d", t->sends);
  t->sends++;
  assert_true(t->sends < 100);
  t->step--;                      /* This step again */
  msgt_deliver(t, &t->client, "+1", "a message unread, which may never go",
               key);
}

static void dfull_again(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_FULL);
  msgt_deliver(t, &t->client, "+1", "a message unread, which may never go",
               "k0");
}

static void dfull_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_true(t->delivered.again);
  assert_int_equal(t->delivered.conversation, t->a);
  assert_int_equal(t->delivered.message, t->second);
  msgt_next(t);
}

static const msgt_step_t g_dfull[] =
{
  dfull_register, dfull_deliver, dfull_again, dfull_end, NULL
};

/* A store too small: queued messages never go to make room */

static void full_send(FAR struct msgt_s *t)
{
  if (t->sends > 0 && t->status != PNUT_STATUS_OK)
    {
      msgt_next(t);
      return;
    }

  t->sends++;
  assert_true(t->sends < 100);
  t->step--;                      /* This step again */
  msgt_send(t, "+1", "a message queued, which may never go");
}

static void full_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_FULL);
  msgt_wait(t);
}

static void full_told(FAR struct msgt_s *t)
{
  assert_true(t->change.full);
  msgt_next(t);
}

static const msgt_step_t g_full[] =
{
  full_send, full_end, full_told, NULL
};

/* Full, then messages deleted: room made, the store no longer full */

static void unfull_delete(FAR struct msgt_s *t)
{
  /* The oldest messages, ids 1, 2, ... in the one conversation; full
   * until the first is deleted
   */

  if (t->second == 0)
    {
      assert_true(t->change.full);
    }

  t->second++;
  msgt_delete(t, 1, t->second);
}

static void unfull_more(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  if (t->second < 6)
    {
      t->step -= 2;               /* unfull_delete again */
    }

  msgt_wait(t);
}

static void unfull_send(FAR struct msgt_s *t)
{
  assert_false(t->change.full);
  msgt_send(t, "+1", "room again");
}

static void unfull_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_next(t);
}

/* A segment that cannot be read: requests fail, until it can and the
 * store is read again
 */

static void retry_send(FAR struct msgt_s *t)
{
  msgt_send(t, "+1", "while broken");
}

static void retry_fix(FAR struct msgt_s *t)
{
  char path[160];

  assert_int_equal(t->status, PNUT_STATUS_INTERNAL);
  assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_STORE);
  snprintf(path, sizeof(path), "%s/%016x-%08x.log", t->store, 1, 1);
  assert_int_equal(rmdir(path), 0);
  assert_int_equal(pnut_timer_start(t->loop, 400, 0, msgt_later, t, NULL),
                   0);
}

static void retry_again(FAR struct msgt_s *t)
{
  msgt_send(t, "+1", "read again");
}

static void retry_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_next(t);
}

static const msgt_step_t g_retry[] =
{
  retry_send, retry_fix, retry_again, retry_end, NULL
};

/* A conversation of deleted messages only, as found at start: gone */

static void empty_wait(FAR struct msgt_s *t)
{
  msgt_wait(t);
}

static void empty_list(FAR struct msgt_s *t)
{
  msgt_convs(t);
}

static void empty_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->convs.conversations_count, 0);
  msgt_next(t);
}

static const msgt_step_t g_empty[] =
{
  empty_wait, empty_list, empty_end, NULL
};

/* A job that fails the same way at every try: answers go on, and the
 * store is not read again and again
 */

static void stuck_wait(FAR struct msgt_s *t)
{
  assert_int_equal(pnut_timer_start(t->loop, 800, 0, msgt_later, t, NULL),
                   0);
}

static void stuck_list(FAR struct msgt_s *t)
{
  t->changes_seen = 0;
  msgt_convs(t);
}

static void stuck_count(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->changes_seen = 0;
  assert_int_equal(pnut_timer_start(t->loop, 800, 0, msgt_later, t, NULL),
                   0);
}

static void stuck_end(FAR struct msgt_s *t)
{
  /* Reading again every 100 ms would announce 8 times */

  assert_true(t->changes_seen <= 1);
  msgt_next(t);
}

static const msgt_step_t g_stuck[] =
{
  stuck_wait, stuck_list, stuck_count, stuck_end, NULL
};

/* A message written with the store itself, before Messages starts */

static void msgt_put(FAR struct store_s *store, FAR struct store_write_s *w,
                     int status, int len, FAR uint64_t *id,
                     FAR uint64_t *conversation)
{
  pnut_messages_message_record_t m;

  memset(&m, 0, sizeof(m));
  m.out    = true;
  m.status = status;
  memset(m.text, 'x', len);
  m.text[len] = '\0';
  assert_int_equal(store_plan_message(store, "sms", "+1", NULL, NULL, &m,
                                          w), 0);
  store_write_run(w);
  assert_int_equal(w->ret, 0);
  assert_int_equal(store_commit(store, w), 0);
  *id           = w->message;
  *conversation = w->conversation;
}

static const msgt_step_t g_unfull[] =
{
  full_send, full_end, full_told, unfull_delete, unfull_more, unfull_send,
  unfull_end, NULL
};

/* The harness */

static void msgt_change(FAR struct pnut_messages_change_reader_s *reader,
                        FAR const pnut_messages_change_t *msg,
                        FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  t->change = *msg;
  t->changes_seen++;
}

static void msgt_other_state(FAR struct pnut_messages_client_s *client,
                             bool connected, FAR void *arg)
{
}

static void msgt_state(FAR struct pnut_messages_client_s *client,
                       bool connected, FAR void *arg)
{
  FAR struct msgt_s *t = arg;

  if (connected && !t->asked)
    {
      t->asked = true;
      t->step  = -1;
      msgt_next(t);
    }
}

/* Notifications, faked: what Messages posts and takes back, kept */

static void fake_log(FAR struct msgt_s *t, bool post,
                     FAR const pnut_notification_t *n, bool quiet,
                     bool forget, FAR const char *group)
{
  FAR struct msgt_call_s *c;

  if (t->ncalls == MSGT_CALLS)
    {
      return;
    }

  c = &t->calls[t->ncalls++];
  memset(c, 0, sizeof(*c));
  c->post   = post;
  c->quiet  = quiet;
  c->forget = forget;
  strlcpy(c->group, group, sizeof(c->group));
  if (n != NULL)
    {
      strlcpy(c->channel, n->channel, sizeof(c->channel));
      strlcpy(c->title, n->title, sizeof(c->title));
      strlcpy(c->text, n->text, sizeof(c->text));
      c->time = n->time;
    }
}

/* The calls about a group, posts or cancels, from the call first on */

static int fake_count(FAR struct msgt_s *t, int first, bool post,
                      FAR const char *group)
{
  int n = 0;
  int i;

  for (i = first; i < t->ncalls; i++)
    {
      n += t->calls[i].post == post &&
           strcmp(t->calls[i].group, group) == 0;
    }

  return n;
}

/* The last call about a group, or NULL */

static FAR const struct msgt_call_s *fake_last(FAR struct msgt_s *t,
                                               FAR const char *group)
{
  int i;

  for (i = t->ncalls - 1; i >= 0; i--)
    {
      if (strcmp(t->calls[i].group, group) == 0)
        {
          return &t->calls[i];
        }
    }

  return NULL;
}

/* Cancels with forget, from the call first on: of a group, or of any
 * (NULL)
 */

static int fake_forgot(FAR struct msgt_s *t, int first,
                       FAR const char *group)
{
  int n = 0;
  int i;

  for (i = first; i < t->ncalls; i++)
    {
      n += !t->calls[i].post && t->calls[i].forget &&
           (group == NULL || strcmp(t->calls[i].group, group) == 0);
    }

  return n;
}

static void fake_post(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_post_request_t *in,
                      FAR void *arg)
{
  FAR struct msgt_s *t = arg;
  pnut_notifications_post_reply_t out;

  t->posts++;
  t->last_post  = in->notification;
  t->last_quiet = in->quiet;
  fake_log(t, true, &in->notification, in->quiet, false,
           in->notification.group);
  if (t->hold)
    {
      assert_true(t->nheld < 16);
      t->held[t->nheld]      = *req;
      t->held_post[t->nheld] = true;
      t->nheld++;
      return;
    }

  memset(&out, 0, sizeof(out));
  out.id = t->posts;
  pnut_notifications_post_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_cancel(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_cancel_request_t *in,
                        FAR void *arg)
{
  FAR struct msgt_s *t = arg;
  pnut_notifications_reply_t out;

  t->cancels++;
  strlcpy(t->last_cancel, in->group, sizeof(t->last_cancel));
  fake_log(t, false, NULL, false, in->forget, in->group);
  if (t->hold)
    {
      assert_true(t->nheld < 16);
      t->held[t->nheld]      = *req;
      t->held_post[t->nheld] = false;
      t->nheld++;
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_fake_notifications =
{
  fake_post, fake_cancel
};

/* The answers held, given now, and those after at once */

static void fake_let_go(FAR struct msgt_s *t)
{
  pnut_notifications_post_reply_t posted;
  pnut_notifications_reply_t out;
  int i;

  t->hold = false;
  for (i = 0; i < t->nheld; i++)
    {
      if (t->held_post[i])
        {
          memset(&posted, 0, sizeof(posted));
          posted.id = i + 1;
          pnut_notifications_post_reply(&t->nserver, &t->held[i],
                                        PNUT_STATUS_OK, &posted);
        }
      else
        {
          memset(&out, 0, sizeof(out));
          pnut_notifications_cancel_reply(&t->nserver, &t->held[i],
                                          PNUT_STATUS_OK, &out);
        }
    }

  t->nheld = 0;
}

/* Notifications away and back while Messages runs: its server closed,
 * then served again, a moment for the client to reach it
 */

static void nt_away(FAR struct msgt_s *t)
{
  pnut_notifications_close(&t->nserver);
  t->serving = false;
  t->hold    = false;             /* Answers held go with it */
  t->nheld   = 0;
  t->k = t->ncalls;
  assert_int_equal(pnut_timer_start(t->loop, 300, 0, msgt_later, t, NULL),
                   0);
}

static void nt_back(FAR struct msgt_s *t)
{
  assert_int_equal(pnut_notifications_serve(t->loop, "notifications", 4,
                                            &g_fake_notifications, t,
                                            &t->nserver), 0);
  t->serving = true;
  assert_int_equal(pnut_timer_start(t->loop, 1000, 0, msgt_later, t, NULL),
                   0);
}

static int msgt_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct msgt_s *t = (FAR struct msgt_s *)
    ((FAR uint8_t *)module - offsetof(struct msgt_s, module));

  if (t->notify)
    {
      assert_int_equal(pnut_notifications_serve(loop, "notifications", 4,
                                                &g_fake_notifications, t,
                                                &t->nserver), 0);
      t->serving = true;
    }

  assert_int_equal(pnut_messages_change_subscribe(loop, msgt_change, t,
                                                  &t->changes), 0);
  assert_int_equal(pnut_messages_connect(loop, MESSAGES_SERVICE,
                                         msgt_other_state, t, &t->other), 0);
  assert_int_equal(pnut_messages_connect(loop, MESSAGES_SERVICE, msgt_state,
                                         t, &t->client), 0);
  pnut_module_ready(module);
  return 0;
}

static void msgt_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct msgt_s *t = (FAR struct msgt_s *)
    ((FAR uint8_t *)module - offsetof(struct msgt_s, module));

  pnut_messages_disconnect(&t->client);
  pnut_messages_disconnect(&t->other);
  pnut_messages_change_unsubscribe(&t->changes);
  if (t->serving)
    {
      pnut_notifications_close(&t->nserver);
      t->serving = false;
    }
}

static void msgt_timeout(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* One run of the program: Messages and the script's module */

static int msgt_run(FAR struct msgt_s *t, FAR const msgt_step_t *steps)
{
  struct pnut_loop_config_s config;
  struct messages_config_s mconfig;
  int ret;

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.dir    = t->store;
  mconfig.limit  = t->limit;
  mconfig.segmax = t->segmax;
  mconfig.retry  = 100;
  mconfig.notifications = t->notify ? "notifications" : NULL;
  messages_init(&t->messages, &mconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->messages.module), 0);

  memset(&t->module, 0, sizeof(t->module));
  t->module.name  = "test";
  t->module.start = msgt_start;
  t->module.stop  = msgt_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  t->steps = steps;
  t->asked = false;
  pnut_timer_start(t->loop, 10000, 0, msgt_timeout, NULL, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  messages_deinit(&t->messages);
  return ret;
}

static FAR struct msgt_s *msgt_new(uint64_t limit, uint32_t segmax)
{
  static int n;
  FAR struct msgt_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-msg-%d-%d", (int)getpid(),
           n++);
  msgt_clean(t->dir);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  snprintf(t->store, sizeof(t->store), "%s/store", t->dir);
  t->limit  = limit;
  t->segmax = segmax;
  return t;
}

static void msgt_free(FAR struct msgt_s *t)
{
  msgt_clean(t->dir);
  free(t);
}

/****************************************************************************
 * Name: test_messages_notify
 *
 * Description:
 *   A message delivered: a notification for its conversation, for the
 *   Messages app, its peer and text, with nothing of either logged; the
 *   conversation read: taken back.  Restarted with a conversation unread:
 *   posted again quietly (RFC 0029, RFC 0020).
 *
 ****************************************************************************/

static void nt_later_timer(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  msgt_next(arg);
}

static void nt_later(FAR struct msgt_s *t)
{
  pnut_timer_start(t->loop, 200, 0, nt_later_timer, t, NULL);
}

static void nt_register(FAR struct msgt_s *t)
{
  msgt_register(t, &t->client, "test");
}

static void nt_deliver(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_deliver(t, &t->client, "+48600100200", "hello there", "k1");
}

static void nt_delivered(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a      = t->delivered.conversation;
  t->second = t->delivered.message;
  nt_later(t);
}

static void nt_posted(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;
  char group[24];

  snprintf(group, sizeof(group), "%llu", (unsigned long long)t->a);
  assert_int_equal(t->posts, 1);
  assert_string_equal(t->last_post.app, "org.pnut.messages");
  assert_string_equal(t->last_post.channel, "new");
  assert_string_equal(t->last_post.group, group);
  assert_string_equal(t->last_post.title, "+48600100200");
  assert_string_equal(t->last_post.text, "hello there");
  assert_string_equal(t->last_post.main.name, "open");
  assert_false(t->last_quiet);

  memset(&in, 0, sizeof(in));
  in.conversation = t->a;
  in.upto         = t->second;
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void nt_read(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  nt_later(t);
}

static void nt_cancelled(FAR struct msgt_s *t)
{
  char group[24];

  snprintf(group, sizeof(group), "%llu", (unsigned long long)t->a);
  assert_int_equal(fake_count(t, 0, false, group), 1);
  assert_false(fake_last(t, group)->post);
  assert_int_equal(fake_forgot(t, 0, NULL), 0);   /* Read: history kept */
  msgt_next(t);
}

static const msgt_step_t g_notify[] =
{
  nt_register, nt_deliver, nt_delivered, nt_posted, nt_read, nt_cancelled,
  NULL
};

static void nt_unread(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_deliver(t, &t->client, "+48600100200", "still unread", "k2");
}

static void nt_end(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_next(t);
}

static const msgt_step_t g_notify_unread[] =
{
  nt_register, nt_unread, nt_end, NULL
};

static void nt_wait(FAR struct msgt_s *t)
{
  nt_later(t);
}

static void nt_list(FAR struct msgt_s *t)
{
  msgt_convs(t);
}

/* Posted again quietly, with its conversation's newest message's time
 * (D11)
 */

static void nt_reposted(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->posts, 1);
  assert_string_equal(t->last_post.text, "still unread");
  assert_true(t->last_quiet);
  assert_true(t->convs.conversations[0].stored > 0);
  assert_int_equal(t->last_post.time, t->convs.conversations[0].stored);
  msgt_next(t);
}

static const msgt_step_t g_notify_again[] =
{
  nt_wait, nt_list, nt_reposted, NULL
};

/* test_messages_notify_resync: Notifications back after conversations
 * were read while it was away: the unread one posted again quietly, every
 * read one taken back, more than a client's calls in flight at once
 */

#define RS_CONVS  12

static void rs_deliver(FAR struct msgt_s *t)
{
  char peer[16];

  if (t->k > 0)
    {
      assert_int_equal(t->status, PNUT_STATUS_OK);
      t->rs_convs[t->k - 1]  = t->delivered.conversation;
      t->rs_newest[t->k - 1] = t->delivered.message;
    }

  if (t->k == RS_CONVS)
    {
      t->k = 0;
      msgt_next(t);
      return;
    }

  snprintf(peer, sizeof(peer), "+4860010%04d", t->k);
  t->step--;                              /* This step again, next */
  msgt_deliver(t, &t->client, peer, "hi", peer);
  t->k++;
}

static void rs_read(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  if (t->k > 0)
    {
      assert_int_equal(t->status, PNUT_STATUS_OK);
    }

  if (t->k == RS_CONVS - 1)               /* The last one stays unread */
    {
      msgt_next(t);
      return;
    }

  memset(&in, 0, sizeof(in));
  in.conversation = t->rs_convs[t->k];
  in.upto         = t->rs_newest[t->k];
  t->step--;
  t->k++;
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static const msgt_step_t g_resync_away[] =
{
  nt_register, rs_deliver, rs_read, NULL
};

static const msgt_step_t g_resync_unread[] =
{
  nt_register, rs_deliver, NULL
};

static void rs_synced(FAR struct msgt_s *t)
{
  assert_int_equal(t->posts, 1);
  assert_true(t->last_quiet);
  assert_int_equal(t->cancels - fake_count(t, 0, false, "full"),
                   RS_CONVS - 1);
  assert_int_equal(fake_forgot(t, 0, NULL), 0);
  msgt_next(t);
}

static const msgt_step_t g_resync_back[] =
{
  nt_wait, rs_synced, NULL
};

static void test_messages_notify_resync(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_away), 0);
  t->notify  = true;
  t->posts   = 0;
  t->cancels = 0;
  assert_int_equal(msgt_run(t, g_resync_back), 0);
  msgt_free(t);
}

/* test_messages_notify_busy: Notifications back with twelve unread
 * conversations, its answers slow: the re-sync goes through them the
 * oldest first (the newest is listed first, its time each one's own),
 * eight calls out; a message delivered meanwhile is posted with its
 * alert once a call comes back, and a conversation deleted meanwhile,
 * one the re-sync went through, makes it miss none
 */

static void sy_wait(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  nt_later(t);
}

/* The conversations' calls (the store's "full" taken back aside), in
 * the order sent
 */

static void sy_order(FAR struct msgt_s *t)
{
  char group[24];
  int n = 0;
  int i;

  assert_int_equal(t->nheld, 8);
  for (i = 0; i < t->ncalls; i++)
    {
      if (strcmp(t->calls[i].group, "full") == 0)
        {
          continue;
        }

      if (n == 0)
        {
          t->a = strtoull(t->calls[i].group, NULL, 10);
        }

      snprintf(group, sizeof(group), "%llu",
               (unsigned long long)t->rs_convs[n++]);
      assert_true(t->calls[i].post);
      assert_true(t->calls[i].quiet);
      assert_string_equal(t->calls[i].group, group);
    }

  assert_true(n >= 7);
  t->k = t->ncalls;
  msgt_deliver(t, &t->client, "+48600999999", "while busy", "busy");
}

/* A message delivered, then the conversation the re-sync went through
 * first deleted
 */

static void sy_delivered(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->b = t->delivered.conversation;
  msgt_delete(t, t->a, 0);
}

static void sy_deleted(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  fake_let_go(t);
  assert_int_equal(pnut_timer_start(t->loop, 500, 0, msgt_later, t, NULL),
                   0);
}

static void sy_check(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[24];
  int loud = 0;
  int i;

  snprintf(group, sizeof(group), "%llu", (unsigned long long)t->b);
  for (i = t->k; i < t->ncalls; i++)
    {
      loud += t->calls[i].post && !t->calls[i].quiet &&
              strcmp(t->calls[i].group, group) == 0;
    }

  assert_int_equal(loud, 1);

  for (i = 0; i < RS_CONVS; i++)
    {
      snprintf(group, sizeof(group), "%llu",
               (unsigned long long)t->rs_convs[i]);
      c = fake_last(t, group);
      assert_non_null(c);
      if (t->rs_convs[i] == t->a)
        {
          assert_false(c->post);
        }
      else
        {
          assert_true(fake_count(t, 0, true, group) >= 1);
        }
    }

  msgt_next(t);
}

static const msgt_step_t g_busy_back[] =
{
  nt_register, sy_wait, sy_order, sy_delivered, sy_deleted, sy_check, NULL
};

/* Notifications going away while a delivery's call waits for room: back,
 * its conversation is posted again quietly, as every other (A26)
 */

static void bw_deliver(FAR struct msgt_s *t)
{
  assert_int_equal(t->nheld, 8);
  msgt_deliver(t, &t->client, "+48600999999", "while busy", "busy");
}

static void bw_delivered(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->b = t->delivered.conversation;
  msgt_next(t);
}

static void bw_check(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[24];

  snprintf(group, sizeof(group), "%llu", (unsigned long long)t->b);
  c = fake_last(t, group);
  assert_non_null(c);
  assert_int_equal(fake_count(t, t->k, true, group), 1);
  assert_true(c->post);
  assert_true(c->quiet);
  msgt_next(t);
}

static const msgt_step_t g_busy_away[] =
{
  nt_register, sy_wait, bw_deliver, bw_delivered, nt_away, nt_back,
  bw_check, NULL
};

static void test_messages_notify_busy_away(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_busy_away), 0);
  msgt_free(t);
}

static void test_messages_notify_busy(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_busy_back), 0);
  msgt_free(t);
}

/* test_messages_notify_away: Notifications away and back while Messages
 * runs (A26): of three conversations unread, one read and one deleted
 * meanwhile; back, the unread one posted again quietly, the read one
 * taken back (its history kept), the deleted one taken back with its
 * "Couldn't send" (D10), their history lines too (R2)
 */

static void aw_deliver(FAR struct msgt_s *t)
{
  char peer[16];

  if (t->k > 0)
    {
      assert_int_equal(t->status, PNUT_STATUS_OK);
      t->rs_convs[t->k - 1]  = t->delivered.conversation;
      t->rs_newest[t->k - 1] = t->delivered.message;
    }

  if (t->k == 3)
    {
      t->k = 0;
      nt_later(t);
      return;
    }

  snprintf(peer, sizeof(peer), "+4860020%04d", t->k);
  t->step--;
  msgt_deliver(t, &t->client, peer, "hi", peer);
  t->k++;
}

static void aw_read(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  assert_int_equal(fake_count(t, 0, true, "full"), 0);
  memset(&in, 0, sizeof(in));
  in.conversation = t->rs_convs[1];
  in.upto         = t->rs_newest[1];
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void aw_delete(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_delete(t, t->rs_convs[2], 0);
}

static void aw_deleted(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->ncalls, t->k);      /* Nothing told while away */
  msgt_next(t);
}

static void aw_check(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[0]);
  c = fake_last(t, group);
  assert_int_equal(fake_count(t, t->k, true, group), 1);
  assert_true(c->post);
  assert_true(c->quiet);

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[1]);
  assert_int_equal(fake_count(t, t->k, false, group), 1);
  assert_false(fake_last(t, group)->forget);      /* Read */

  /* Deleted: both taken back with their history lines */

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[2]);
  assert_int_equal(fake_count(t, t->k, false, group), 1);
  assert_int_equal(fake_forgot(t, t->k, group), 1);
  snprintf(group, sizeof(group), "failed-%llu",
           (unsigned long long)t->rs_convs[2]);
  assert_int_equal(fake_count(t, t->k, false, group), 1);
  assert_int_equal(fake_forgot(t, t->k, group), 1);
  assert_int_equal(fake_forgot(t, t->k, NULL), 2);
  msgt_next(t);
}

static const msgt_step_t g_away[] =
{
  nt_register, aw_deliver, nt_away, aw_read, aw_delete, aw_deleted,
  nt_back, aw_check, NULL
};

static void test_messages_notify_away(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_away), 0);
  msgt_free(t);
}

static void test_messages_notify(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  char path[96];
  char log[4096];
  ssize_t n;
  int saved;
  int fd;

  /* What is logged: neither the text nor the number */

  snprintf(path, sizeof(path), "%s.log", t->dir);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  fflush(stderr);
  saved = dup(2);
  dup2(fd, 2);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_notify), 0);

  fflush(stderr);
  dup2(saved, 2);
  close(saved);
  close(fd);
  fd = open(path, O_RDONLY);
  n  = read(fd, log, sizeof(log) - 1);
  close(fd);
  unlink(path);
  log[n > 0 ? n : 0] = '\0';
  assert_null(strstr(log, "hello there"));
  assert_null(strstr(log, "600100200"));

  /* Unread at a restart: posted again, quietly */

  t->notify = false;
  assert_int_equal(msgt_run(t, g_notify_unread), 0);
  t->notify = true;
  t->posts  = 0;
  assert_int_equal(msgt_run(t, g_notify_again), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_notify_full
 *
 * Description:
 *   The store full: "A message could not be kept", once, with an alert;
 *   Notifications back while it is still full: posted again quietly; room
 *   made: taken back; full again later: posted again.  Started again
 *   still full: posted again quietly, not taken back.  Room made while
 *   Notifications was away, and Messages started again: taken back as
 *   Notifications is reached, which may have kept it (D10).
 *
 ****************************************************************************/

static void nf_loud(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_int_equal(fake_count(t, t->k, true, "full"), 1);
  assert_non_null(c);
  assert_true(c->post);
  assert_false(c->quiet);
  assert_string_equal(c->channel, "full");
  assert_string_equal(c->title, "Messages");
  assert_string_equal(c->text, "A message could not be kept");
  msgt_next(t);
}

static void nf_quiet(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_int_equal(fake_count(t, t->k, true, "full"), 1);
  assert_true(c->post);
  assert_true(c->quiet);
  msgt_next(t);
}

static void nf_room(FAR struct msgt_s *t)
{
  t->second++;
  msgt_delete(t, 1, t->second);
}

static void nf_room_more(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  if (t->second < 6)
    {
      t->step -= 2;               /* nf_room again */
    }

  msgt_wait(t);
}

static void nf_taken(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_false(t->change.full);
  assert_false(c->post);
  assert_false(c->forget);
  t->k = t->ncalls;
  msgt_next(t);
}

static const msgt_step_t g_nfull[] =
{
  full_send, full_end, full_told, nf_loud, nt_away, nt_back, nf_quiet,
  nf_room, nf_room_more, nf_taken, full_send, full_end, full_told, nf_loud,
  NULL
};

/* Started again still full, found full as room cannot be made: told
 * again quietly (it may be kept from before, or dismissed), never taken
 * back first
 */

static void nf_none(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_non_null(c);
  assert_int_equal(fake_count(t, 0, false, "full"), 0);
  assert_int_equal(fake_count(t, 0, true, "full"), 1);
  assert_true(c->quiet);
  msgt_next(t);
}

static const msgt_step_t g_nfull_still[] =
{
  nt_wait, nf_none, NULL
};

/* Room made while Notifications is away: the conversation deleted */

static void nf_clear(FAR struct msgt_s *t)
{
  msgt_delete(t, 1, 0);
}

static void nf_cleared(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_wait(t);
}

static void nf_unfull(FAR struct msgt_s *t)
{
  assert_false(t->change.full);
  msgt_next(t);
}

static const msgt_step_t g_nfull_away[] =
{
  nf_clear, nf_cleared, nf_unfull, NULL
};

static void nf_taken_start(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_non_null(c);
  assert_false(c->post);
  assert_false(c->forget);
  assert_int_equal(fake_count(t, 0, true, "full"), 0);
  msgt_next(t);
}

static const msgt_step_t g_nfull_back[] =
{
  nt_wait, nf_taken_start, NULL
};

static void test_messages_notify_full(void **state)
{
  FAR struct msgt_s *t = msgt_new(600, 300);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_nfull), 0);

  t->ncalls = 0;
  assert_int_equal(msgt_run(t, g_nfull_still), 0);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_nfull_away), 0);

  t->notify = true;
  t->ncalls = 0;
  assert_int_equal(msgt_run(t, g_nfull_back), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_notify_full_polish
 *
 * Description:
 *   The store full on a phone in Polish: the notification's title, which is
 *   the app's name, and its text, both in Polish.
 *
 ****************************************************************************/

/* The slot holding the Polish pack (the top-level Makefile's `make
 * packs`), Polish chosen; empty, English chosen, for false
 */

static void nf_polish_slot(bool polish)
{
  FAR const char *slot = CONFIG_LIBC_LOCALE_PATH;
  FAR const char *pack = CONFIG_LIBC_LOCALE_PATH "/pl";

  mkdir(slot, 0755);
  unlink(pack);
  if (polish)
    {
      assert_int_equal(symlink(PACKS_DIR "/pl", pack), 0);
    }

  assert_int_equal(pnut_language_choose(slot, polish ? "pl" : NULL), 0);
}

static int nf_polish_setup(void **state)
{
  nf_polish_slot(true);
  return 0;
}

static int nf_polish_teardown(void **state)
{
  nf_polish_slot(false);
  return 0;
}

static void nf_polish(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_non_null(c);
  assert_true(c->post);
  assert_string_equal(c->title, "Wiadomo\xc5\x9b" "ci");
  assert_string_equal(c->text, "Nie zachowano wiadomo\xc5\x9b" "ci");
  msgt_next(t);
}

static const msgt_step_t g_nfull_polish[] =
{
  full_send, full_end, full_told, nf_polish, NULL
};

static void test_messages_notify_full_polish(void **state)
{
  FAR struct msgt_s *t = msgt_new(600, 300);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_nfull_polish), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_notify_failed
 *
 * Description:
 *   A message that could not be sent: "Couldn't send", with an alert, its
 *   title the peer, opening the conversation; taken back when the
 *   conversation is opened (marked read), when a message is sent into it
 *   again, and, with the conversation's own, when it is deleted (D10); only
 *   then are its history lines taken too (R2).
 *
 ****************************************************************************/

static void nfl_failed_group(FAR struct msgt_s *t, FAR char *group,
                             size_t size)
{
  snprintf(group, size, "failed-%llu", (unsigned long long)t->a);
}

static void nfl_reg(FAR struct msgt_s *t)
{
  t->take_open = -1;
  t->take_end  = -1;
  msgt_register(t, &t->client, "sms");
}

static void nfl_send(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_send(t, "+7", "first");
}

static void nfl_take(FAR struct msgt_s *t)
{
  pnut_messages_take_request_t in;

  assert_int_equal(t->status, PNUT_STATUS_OK);
  memset(&in, 0, sizeof(in));
  t->waits = 1;
  assert_int_equal(pnut_messages_take(&t->client, &in, 1, 0,
                                      msgt_take_opened, msgt_taken, t,
                                      &t->sno), 0);
}

/* The item taken last: reported failed */

static void nfl_fail(FAR struct msgt_s *t)
{
  t->a = t->items[(t->taken - 1) % 4].conversation;
  msgt_report(t, &t->client, t->items[(t->taken - 1) % 4].message,
              PNUT_MESSAGES_MESSAGE_STATUS_FAILED, "no network");
}

static void nfl_reported(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_wait(t);
}

static void nfl_posted(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];
  uint64_t conv = 0;
  int i;

  nfl_failed_group(t, group, sizeof(group));
  c = fake_last(t, group);
  assert_non_null(c);
  assert_true(c->post);
  assert_false(c->quiet);
  assert_string_equal(c->channel, "failed");
  assert_string_equal(c->title, "+7");
  assert_string_equal(c->text, "Couldn\xe2\x80\x99t send");
  assert_string_equal(t->last_post.main.name, "open");
  for (i = 0; i < 8; i++)
    {
      conv |= (uint64_t)t->last_post.main.data.bytes[i] << (8 * i);
    }

  assert_int_equal(conv, t->a);
  msgt_next(t);
}

/* Opened: the app marks the conversation read, nothing unread in it */

static void nfl_open(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = t->a;
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void nfl_taken(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  c = fake_last(t, group);
  assert_non_null(c);
  assert_false(c->post);
  assert_false(c->forget);        /* Opened, sent again: history kept */
  msgt_next(t);
}

/* Another failed, the Take's credit given: then one sent again */

static void nfl_second(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->waits = 2;
  assert_int_equal(pnut_messages_take_credit(&t->client, t->sno, 1), 0);
  msgt_send(t, "+7", "second");
}

static void nfl_again(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_send(t, "+7", "third");
}

/* The third failed too: the conversation deleted */

static void nfl_third(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->waits = 1;
  assert_int_equal(pnut_messages_take_credit(&t->client, t->sno, 1), 0);
}

static void nfl_delete(FAR struct msgt_s *t)
{
  msgt_delete(t, t->a, 0);
}

static void nfl_gone(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  c = fake_last(t, group);
  assert_non_null(c);
  assert_false(c->post);
  assert_true(c->forget);         /* Deleted: its history lines go too */
  snprintf(group, sizeof(group), "%llu", (unsigned long long)t->a);
  c = fake_last(t, group);
  assert_non_null(c);
  assert_false(c->post);
  assert_true(c->forget);
  assert_int_equal(fake_forgot(t, 0, NULL), 2);
  msgt_next(t);
}

static const msgt_step_t g_nfailed[] =
{
  nfl_reg, nfl_send, nfl_take, nfl_fail, nfl_reported, nfl_posted,
  nfl_open, nfl_reported, nfl_taken,
  nfl_second, nfl_fail, nfl_reported, nfl_posted, nfl_again, nfl_reported,
  nfl_taken,
  nfl_third, nfl_fail, nfl_reported, nfl_posted, nfl_delete, nfl_reported,
  nfl_gone, NULL
};

static void test_messages_notify_failed(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_nfailed), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_notify_unreadable
 *
 * Description:
 *   A queued message that cannot be read back as its transport takes it
 *   (its record damaged): failed, and "Couldn't send" posted for it as
 *   for one its transport reported failed.
 *
 ****************************************************************************/

static void ur_send(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  msgt_send(t, "+7", "queued, then damaged");
}

/* Its record's last byte (its check's) changed on flash; then taken */

static void ur_break(FAR struct msgt_s *t)
{
  pnut_messages_take_request_t in;
  char path[160];
  uint8_t b;
  off_t end;
  int fd;

  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->sent.conversation;
  snprintf(path, sizeof(path), "%s/%016llx-%08x.log", t->store,
           (unsigned long long)t->a, 1);
  fd = open(path, O_RDWR);
  assert_true(fd >= 0);
  end = lseek(fd, -1, SEEK_END);
  assert_true(end > 0);
  assert_int_equal(read(fd, &b, 1), 1);
  b ^= 0xff;
  assert_int_equal(pwrite(fd, &b, 1, end), 1);
  close(fd);

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_messages_take(&t->client, &in, 1, 0,
                                      msgt_take_opened, msgt_taken, t,
                                      &t->sno), 0);
  assert_int_equal(pnut_timer_start(t->loop, 500, 0, msgt_later, t, NULL),
                   0);
}

static void ur_failed(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  assert_int_equal(t->taken, 0);
  snprintf(group, sizeof(group), "failed-%llu", (unsigned long long)t->a);
  c = fake_last(t, group);
  assert_non_null(c);
  assert_true(c->post);
  assert_false(c->quiet);
  assert_string_equal(c->channel, "failed");
  assert_string_equal(c->title, "+7");
  msgt_next(t);
}

static const msgt_step_t g_unreadable[] =
{
  nfl_reg, ur_send, ur_break, ur_failed, NULL
};

/* test_messages_notify_busy_failed: while the re-sync's calls are out, a
 * message sent, failed, then its conversation opened: its calls wait,
 * and go in that order; "Couldn't send" is taken back at the end.  One
 * failed while they are out, not opened: posted once there is room, its
 * alert kept by the wait.
 */

static void bf_reg(FAR struct msgt_s *t)
{
  t->take_open = -1;
  t->take_end  = -1;
  msgt_register(t, &t->client, "sms");
}

static void bf_send(FAR struct msgt_s *t)
{
  assert_int_equal(t->nheld, 8);
  msgt_send(t, "+7", "while busy");
}

static void bf_let_go(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  fake_let_go(t);
  assert_int_equal(pnut_timer_start(t->loop, 500, 0, msgt_later, t, NULL),
                   0);
}

static const msgt_step_t g_busy_failed[] =
{
  bf_reg, sy_wait, bf_send, nfl_take, nfl_fail, nfl_open, bf_let_go,
  nfl_taken, NULL
};

static void bf_loud(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  c = fake_last(t, group);
  assert_non_null(c);
  assert_int_equal(fake_count(t, 0, true, group), 1);
  assert_true(c->post);
  assert_false(c->quiet);
  assert_string_equal(c->channel, "failed");
  msgt_next(t);
}

static const msgt_step_t g_busy_failed_loud[] =
{
  bf_reg, sy_wait, bf_send, nfl_take, nfl_fail, bf_let_go, bf_loud, NULL
};

static void test_messages_notify_busy_failed(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_busy_failed), 0);
  msgt_free(t);

  t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_busy_failed_loud), 0);
  msgt_free(t);
}

/* test_messages_notify_full_busy: started again over its limit with
 * twelve conversations unread, which may not go to make room: found full
 * while the re-sync's calls are out, "A message could not be kept" waits
 * with the other calls and is posted, quietly, once there is room (its
 * answers held, or given at once); room made by a deletion while the
 * calls are out: taken back once there is room, the post waiting for it
 * no longer sent.  Started within its limit, found full by a send while
 * the calls are out: posted once there is room, its alert kept by the
 * wait.
 */

static void fb_posted(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_true(t->change.full);
  assert_non_null(c);
  assert_int_equal(fake_count(t, 0, true, "full"), 1);
  assert_int_equal(fake_count(t, 0, false, "full"), 0);
  assert_true(c->post);
  assert_true(c->quiet);
  msgt_next(t);
}

static const msgt_step_t g_full_busy[] =
{
  nt_register, sy_wait, bf_let_go, fb_posted, NULL
};

static const msgt_step_t g_full_busy_now[] =
{
  nt_register, sy_wait, fb_posted, NULL
};

/* The oldest conversation deleted while the re-sync's calls are out */

static void fb_delete(FAR struct msgt_s *t)
{
  assert_int_equal(t->nheld, 8);
  msgt_delete(t, t->rs_convs[0], 0);
}

static void fb_taken(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c = fake_last(t, "full");

  assert_false(t->change.full);
  assert_non_null(c);
  assert_false(c->post);
  assert_int_equal(fake_count(t, 0, false, "full"), 1);
  assert_int_equal(fake_count(t, 0, true, "full"), 0);
  msgt_next(t);
}

static const msgt_step_t g_full_busy_room[] =
{
  nt_register, sy_wait, fb_delete, bf_let_go, fb_taken, NULL
};

/* Found full while the calls are out: their answers given */

static void fb_let_go(FAR struct msgt_s *t)
{
  assert_int_equal(t->nheld, 8);
  fake_let_go(t);
  assert_int_equal(pnut_timer_start(t->loop, 500, 0, msgt_later, t, NULL),
                   0);
}

static const msgt_step_t g_full_busy_loud[] =
{
  nt_register, sy_wait, full_send, full_end, full_told, fb_let_go, nf_loud,
  NULL
};

static void test_messages_notify_full_busy(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);

  /* 852 bytes: over 800, within it once one conversation goes */

  t->limit  = 800;
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_full_busy), 0);

  t->ncalls = 0;
  t->hold   = false;
  assert_int_equal(msgt_run(t, g_full_busy_now), 0);

  t->ncalls = 0;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_full_busy_room), 0);
  msgt_free(t);

  t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->limit  = 1000;
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_full_busy_loud), 0);
  msgt_free(t);
}

/* test_messages_notify_failed_away: a message that fails while
 * Notifications is away: nothing told then; once it is back, "Couldn't
 * send" is posted, quietly (R8).  One that failed while every call was
 * out, its post waiting for room with an alert, and Notifications went
 * away: posted quietly once it is back, as every other (A26).  One that
 * failed while away, its conversation opened, or sent into again, before
 * Notifications is back: never posted, only taken back (R9, R10).
 */

static void fa_none(FAR struct msgt_s *t)
{
  assert_int_equal(t->ncalls, t->k);      /* Nothing told while away */
  msgt_next(t);
}

static void fa_quiet(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  c = fake_last(t, group);
  assert_non_null(c);
  assert_int_equal(fake_count(t, t->k, true, group), 1);
  assert_true(c->post);
  assert_true(c->quiet);
  assert_string_equal(c->channel, "failed");
  assert_string_equal(c->title, "+7");
  assert_string_equal(c->text, "Couldn\xe2\x80\x99t send");
  msgt_next(t);
}

static const msgt_step_t g_failed_away[] =
{
  nfl_reg, nfl_send, nfl_take, nt_away, nfl_fail, nfl_reported, fa_none,
  nt_back, fa_quiet, NULL
};

static const msgt_step_t g_failed_busy_away[] =
{
  bf_reg, sy_wait, bf_send, nfl_take, nfl_fail, nfl_reported, nt_away,
  nt_back, fa_quiet, NULL
};

/* Taken back before Notifications is back: never posted, only taken
 * back, its history kept (R9, R10)
 */

static void fa_not_posted(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  assert_int_equal(fake_count(t, t->k, true, group), 0);
  assert_int_equal(fake_count(t, t->k, false, group), 1);
  c = fake_last(t, group);
  assert_false(c->post);
  assert_false(c->forget);
  msgt_next(t);
}

static const msgt_step_t g_failed_away_opened[] =
{
  nfl_reg, nfl_send, nfl_take, nt_away, nfl_fail, nfl_reported, fa_none,
  nfl_open, nfl_reported, fa_none, nt_back, fa_not_posted, NULL
};

static const msgt_step_t g_failed_away_sent[] =
{
  nfl_reg, nfl_send, nfl_take, nt_away, nfl_fail, nfl_reported, fa_none,
  nfl_again, nfl_reported, fa_none, nt_back, fa_not_posted, NULL
};

/* Posted late, it carries the time the send failed, not the time it is
 * posted, so that Notifications places it by that time (R51, R6): more
 * than a second between the failure and Notifications back
 */

static int64_t g_failed_from;           /* Around the failure, s */
static int64_t g_failed_to;
static int g_failed_tries;

static void fa_fail_timed(FAR struct msgt_s *t)
{
  g_failed_tries = 0;
  g_failed_from  = (int64_t)time(NULL);
  nfl_fail(t);
}

static void fa_failed(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  g_failed_to = (int64_t)time(NULL);
  assert_int_equal(t->ncalls, t->k);      /* Nothing told while away */
  assert_int_equal(pnut_timer_start(t->loop, 1200, 0, msgt_later, t,
                                    NULL), 0);
}

static void fa_quiet_timed(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  c = fake_last(t, group);
  assert_non_null(c);
  if (!c->post && g_failed_tries++ < 20)
    {
      /* Messages' connection back after its retry: looked at again */

      t->step--;
      assert_int_equal(pnut_timer_start(t->loop, 200, 0, msgt_later, t,
                                        NULL), 0);
      return;
    }

  assert_true(c->post);
  assert_true(c->quiet);
  assert_true(c->time >= g_failed_from);
  assert_true(c->time <= g_failed_to);
  assert_true(c->time < (int64_t)time(NULL));
  msgt_next(t);
}

static const msgt_step_t g_failed_away_time[] =
{
  nfl_reg, nfl_send, nfl_take, nt_away, fa_fail_timed, fa_failed, nt_back,
  fa_quiet_timed, NULL
};

static void test_messages_notify_failed_away(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_failed_away), 0);
  msgt_free(t);

  t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  t->notify = true;
  assert_int_equal(msgt_run(t, g_failed_away_opened), 0);
  msgt_free(t);

  t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  t->notify = true;
  assert_int_equal(msgt_run(t, g_failed_away_sent), 0);
  msgt_free(t);

  t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  t->notify = true;
  assert_int_equal(msgt_run(t, g_failed_away_time), 0);
  msgt_free(t);

  t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_failed_busy_away), 0);
  msgt_free(t);
}

/* test_messages_notify_resync_cap: Notifications reached with twenty
 * conversations unread: only the newest are posted again, oldest first,
 * as many as Notifications keeps of an app (16) less the notices
 * Messages has up (R7, R20); the older ones get no call.  None up: 16.
 * The store over its limit, its full up: 15.  A "Couldn't send" up,
 * Notifications away and back: 15; taken back, away and back again: 16.
 * The oldest read while Notifications is away: taken back all the same.
 */

#define CP_CONVS  20

static void cp_deliver(FAR struct msgt_s *t)
{
  char peer[16];

  if (t->k > 0)
    {
      assert_int_equal(t->status, PNUT_STATUS_OK);
      t->rs_convs[t->k - 1]  = t->delivered.conversation;
      t->rs_newest[t->k - 1] = t->delivered.message;
    }

  if (t->k == CP_CONVS)
    {
      t->k = 0;
      msgt_next(t);
      return;
    }

  snprintf(peer, sizeof(peer), "+4860030%04d", t->k);
  t->step--;                              /* This step again, next */
  msgt_deliver(t, &t->client, peer, "hi", peer);
  t->k++;
}

static const msgt_step_t g_cap_unread[] =
{
  nt_register, cp_deliver, NULL
};

/* The conversations' posts from the call first on: the newest n, in
 * the order delivered (the oldest first); no call for the older ones
 * from the one older on
 */

static void cp_check_from(FAR struct msgt_s *t, int first, int n,
                          int older)
{
  char group[24];
  int posted = 0;
  int i;

  for (i = first; i < t->ncalls; i++)
    {
      if (!t->calls[i].post || strcmp(t->calls[i].group, "full") == 0 ||
          strncmp(t->calls[i].group, "failed-", 7) == 0)
        {
          continue;
        }

      assert_true(posted < n);
      snprintf(group, sizeof(group), "%llu",
               (unsigned long long)t->rs_convs[CP_CONVS - n + posted]);
      assert_string_equal(t->calls[i].group, group);
      assert_true(t->calls[i].quiet);
      posted++;
    }

  assert_int_equal(posted, n);
  for (i = older; i < CP_CONVS - n; i++)
    {
      snprintf(group, sizeof(group), "%llu",
               (unsigned long long)t->rs_convs[i]);
      assert_int_equal(fake_count(t, first, true, group), 0);
      assert_int_equal(fake_count(t, first, false, group), 0);
    }
}

static void cp_check(FAR struct msgt_s *t, int first, int n)
{
  cp_check_from(t, first, n, 0);
}

static void cp_none_up(FAR struct msgt_s *t)
{
  cp_check(t, 0, 16);
  msgt_next(t);
}

static const msgt_step_t g_cap_none[] =
{
  nt_wait, cp_none_up, NULL
};

static void cp_full_up(FAR struct msgt_s *t)
{
  assert_true(t->change.full);
  assert_int_equal(fake_count(t, 0, true, "full"), 1);
  cp_check(t, 0, 15);
  msgt_next(t);
}

static const msgt_step_t g_cap_full[] =
{
  nt_wait, cp_full_up, NULL
};

static void cp_failed_up(FAR struct msgt_s *t)
{
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  assert_int_equal(fake_count(t, 0, true, group), 1);
  assert_int_equal(fake_count(t, 0, false, group), 1);    /* Its Send's */
  assert_true(fake_last(t, group)->post);
  cp_check(t, t->k, 15);
  msgt_next(t);
}

static void cp_unfailed(FAR struct msgt_s *t)
{
  cp_check(t, t->k, 16);
  msgt_next(t);
}

static void cp_read_oldest(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = t->rs_convs[0];
  in.upto         = t->rs_newest[0];
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void cp_oldest_taken(FAR struct msgt_s *t)
{
  char group[24];

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[0]);
  assert_int_equal(fake_count(t, t->k, false, group), 1);
  assert_int_equal(fake_count(t, t->k, true, group), 0);
  cp_check_from(t, t->k, 16, 1);
  msgt_next(t);
}

static const msgt_step_t g_cap_failed[] =
{
  nfl_reg, nfl_send, nfl_take, nfl_fail, nfl_reported, nt_away, nt_back,
  cp_failed_up, nfl_open, nfl_reported, nt_away, nt_back, cp_unfailed,
  nt_away, cp_read_oldest, nfl_reported, nt_back, cp_oldest_taken, NULL
};

static void test_messages_notify_resync_cap(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_cap_unread), 0);
  t->notify = true;
  assert_int_equal(msgt_run(t, g_cap_none), 0);

  /* 1420 bytes: over 1400, and no unread message may go */

  t->ncalls = 0;
  t->limit  = 1400;
  assert_int_equal(msgt_run(t, g_cap_full), 0);

  t->ncalls = 0;
  t->limit  = 64 * 1024;
  assert_int_equal(msgt_run(t, g_cap_failed), 0);
  msgt_free(t);
}

/* test_messages_notify_resync_newest: twenty conversations unread, then,
 * a second later, a message into the oldest of them: it is the newest by
 * its time, so Notifications reached posts it, the last, with the fifteen
 * delivered last; the four delivered after it at first get no call (R7,
 * R20)
 */

static void nn_later(FAR struct msgt_s *t)
{
  /* The store keeps a message's time in seconds: one is past */

  assert_int_equal(pnut_timer_start(t->loop, 1100, 0, msgt_later, t, NULL),
                   0);
}

static void nn_deliver(FAR struct msgt_s *t)
{
  msgt_deliver(t, &t->client, "+48600300000", "later", "later");
}

static void nn_delivered(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->delivered.conversation, t->rs_convs[0]);
  msgt_next(t);
}

static const msgt_step_t g_newest_unread[] =
{
  nt_register, cp_deliver, nn_later, nn_deliver, nn_delivered, NULL
};

/* The conversations' posts: rs_convs[5] to [19], then rs_convs[0] */

static void nn_check(FAR struct msgt_s *t)
{
  char group[24];
  int posted = 0;
  int want;
  int i;

  for (i = 0; i < t->ncalls; i++)
    {
      if (!t->calls[i].post || strcmp(t->calls[i].group, "full") == 0 ||
          strncmp(t->calls[i].group, "failed-", 7) == 0)
        {
          continue;
        }

      assert_true(posted < 16);
      want = posted < 15 ? CP_CONVS - 15 + posted : 0;
      snprintf(group, sizeof(group), "%llu",
               (unsigned long long)t->rs_convs[want]);
      assert_string_equal(t->calls[i].group, group);
      assert_true(t->calls[i].quiet);
      posted++;
    }

  assert_int_equal(posted, 16);
  for (i = 1; i < CP_CONVS - 15; i++)
    {
      snprintf(group, sizeof(group), "%llu",
               (unsigned long long)t->rs_convs[i]);
      assert_int_equal(fake_count(t, 0, true, group), 0);
      assert_int_equal(fake_count(t, 0, false, group), 0);
    }

  msgt_next(t);
}

static const msgt_step_t g_newest_back[] =
{
  nt_wait, nn_check, NULL
};

static void test_messages_notify_resync_newest(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_newest_unread), 0);
  t->notify = true;
  assert_int_equal(msgt_run(t, g_newest_back), 0);
  msgt_free(t);
}

/* test_messages_notify_failed_many: two conversations unread, then a
 * message that could not be sent in each of seventeen others: Messages
 * counts sixteen "Couldn't send" up at most, the oldest forgotten, as
 * Notifications keeps an app's sixteen (D8); the newest of them opened,
 * Notifications away and back: fifteen up, so only the newer unread
 * conversation is posted again, the older gets no call (R20)
 */

#define FM_FAILED (MESSAGES_NOTICES + 1)

/* rs_convs: the seventeen failed, then the two unread, the older first */

static void fm_deliver(FAR struct msgt_s *t)
{
  char peer[16];

  assert_int_equal(t->status, PNUT_STATUS_OK);
  if (t->k > 0)
    {
      t->rs_convs[FM_FAILED + t->k - 1] = t->delivered.conversation;
    }

  if (t->k == 2)
    {
      t->k = 0;
      msgt_next(t);
      return;
    }

  snprintf(peer, sizeof(peer), "+4860050%04d", t->k);
  t->step--;                              /* This step again, next */
  t->k++;
  msgt_deliver(t, &t->client, peer, "unread", peer);
}

/* One message into each conversation; then the first taken */

static void fm_send(FAR struct msgt_s *t)
{
  pnut_messages_take_request_t in;
  char peer[16];

  assert_int_equal(t->status, PNUT_STATUS_OK);
  if (t->k == FM_FAILED)
    {
      t->k = 0;
      memset(&in, 0, sizeof(in));
      t->waits = 1;
      assert_int_equal(pnut_messages_take(&t->client, &in, 1, 0,
                                          msgt_take_opened, msgt_taken, t,
                                          &t->sno), 0);
      return;
    }

  snprintf(peer, sizeof(peer), "+4860040%04d", t->k);
  t->step--;                              /* This step again, next */
  t->k++;
  msgt_send(t, peer, "may not go");
}

/* Each taken reported failed; the next taken once it is answered */

static void fm_failed(FAR struct msgt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->rs_convs[t->k++] = t->a;
  if (t->k < FM_FAILED)
    {
      t->step -= 2;                       /* nfl_fail, once taken */
      t->waits = 1;
      assert_int_equal(pnut_messages_take_credit(&t->client, t->sno, 1),
                       0);
      return;
    }

  msgt_wait(t);
}

/* Each posted with its alert; then the newest opened */

static void fm_posted(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;
  char group[32];
  int i;

  for (i = 0; i < FM_FAILED; i++)
    {
      snprintf(group, sizeof(group), "failed-%llu",
               (unsigned long long)t->rs_convs[i]);
      assert_int_equal(fake_count(t, 0, true, group), 1);
      assert_false(fake_last(t, group)->quiet);
    }

  memset(&in, 0, sizeof(in));
  in.conversation = t->rs_convs[FM_FAILED - 1];
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void fm_resynced(FAR struct msgt_s *t)
{
  FAR const struct msgt_call_s *c;
  char group[24];

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[FM_FAILED + 1]);
  assert_int_equal(fake_count(t, t->k, true, group), 1);
  c = fake_last(t, group);
  assert_true(c->post);
  assert_true(c->quiet);

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[FM_FAILED]);
  assert_int_equal(fake_count(t, t->k, true, group), 0);
  assert_int_equal(fake_count(t, t->k, false, group), 0);
  msgt_next(t);
}

static const msgt_step_t g_failed_many[] =
{
  bf_reg, fm_deliver, fm_send, nfl_fail, fm_failed, fm_posted,
  nfl_reported, nt_away, nt_back, fm_resynced, NULL
};

static void test_messages_notify_failed_many(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_failed_many), 0);
  msgt_free(t);
}

/* test_messages_notify_failed_read: a message that could not be sent,
 * then a reply in its conversation: marked read (a change made), its
 * "Couldn't send" is taken back (R9)
 */

static void fr_reply(FAR struct msgt_s *t)
{
  msgt_deliver(t, &t->client, "+7", "a reply", "r1");
}

static void fr_mark(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->delivered.conversation, t->a);
  memset(&in, 0, sizeof(in));
  in.conversation = t->a;
  in.upto         = t->delivered.message;
  t->k = t->ncalls;
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void fr_taken(FAR struct msgt_s *t)
{
  char group[32];

  nfl_failed_group(t, group, sizeof(group));
  assert_int_equal(fake_count(t, t->k, false, group), 1);
  assert_int_equal(t->change.unread, 0);  /* The Mark read changed it */
  nfl_taken(t);
}

static const msgt_step_t g_failed_read[] =
{
  nfl_reg, nfl_send, nfl_take, nfl_fail, nfl_reported, nfl_posted,
  fr_reply, fr_mark, nfl_reported, fr_taken, NULL
};

static void test_messages_notify_failed_read(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_failed_read), 0);
  msgt_free(t);
}

/* test_messages_notify_busy_join: while the re-sync's calls are out, the
 * newest conversation read (its call waits, quiet), then a message
 * delivered into it: the waiting call takes its alert, posted loudly once
 * there is room
 */

static void jn_read(FAR struct msgt_s *t)
{
  pnut_messages_mark_read_request_t in;

  assert_int_equal(t->nheld, 8);
  memset(&in, 0, sizeof(in));
  in.conversation = t->rs_convs[RS_CONVS - 1];
  in.upto         = t->rs_newest[RS_CONVS - 1];
  assert_int_equal(pnut_messages_mark_read(&t->client, &in, 0, msgt_done,
                                           t), 0);
}

static void jn_deliver(FAR struct msgt_s *t)
{
  char peer[16];

  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->nheld, 8);          /* Its call waits */
  snprintf(peer, sizeof(peer), "+4860010%04d", RS_CONVS - 1);
  msgt_deliver(t, &t->client, peer, "again", "again");
}

static void jn_check(FAR struct msgt_s *t)
{
  char group[24];
  int loud = 0;
  int i;

  snprintf(group, sizeof(group), "%llu",
           (unsigned long long)t->rs_convs[RS_CONVS - 1]);
  for (i = 0; i < t->ncalls; i++)
    {
      loud += t->calls[i].post && !t->calls[i].quiet &&
              strcmp(t->calls[i].group, group) == 0;
    }

  assert_int_equal(loud, 1);
  msgt_next(t);
}

static const msgt_step_t g_busy_join[] =
{
  nt_register, sy_wait, jn_read, jn_deliver, bf_let_go, jn_check, NULL
};

static void test_messages_notify_busy_join(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = false;
  assert_int_equal(msgt_run(t, g_resync_unread), 0);
  t->notify = true;
  t->hold   = true;
  assert_int_equal(msgt_run(t, g_busy_join), 0);
  msgt_free(t);
}

static void test_messages_notify_unreadable(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  t->notify = true;
  assert_int_equal(msgt_run(t, g_unreadable), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_life
 *
 * Description:
 *   Messages sent into two conversations, listed and read; the newest
 *   deleted, and the newest text read again; a conversation removed; a
 *   wrong request refused; the topic told each time; all of it the same
 *   after a restart.
 *
 ****************************************************************************/

static void test_messages_life(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  assert_int_equal(msgt_run(t, g_life), 0);
  assert_true(t->changes_seen >= 5);
  assert_int_equal(t->change.unread, 0);
  assert_false(t->change.full);

  assert_int_equal(msgt_run(t, g_again), 0);

  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_long
 *
 * Description:
 *   A text of the longest kind read back whole.
 *
 ****************************************************************************/

static void test_messages_long(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  assert_int_equal(msgt_run(t, g_long_steps), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_transport
 *
 * Description:
 *   A transport delivers once registered, on the connection it registered
 *   on alone, the newest one; a key is stored once, also deleted since and
 *   after a restart; a delivery without a key or a peer refused; an unread
 *   message counts on the topic, and one come since a read stays unread;
 *   a store full of unread messages refuses a delivery, and answers one
 *   whose key it holds.
 *
 ****************************************************************************/

static void test_messages_transport(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  assert_int_equal(msgt_run(t, g_transport), 0);
  assert_int_equal(msgt_run(t, g_transport_again), 0);
  msgt_free(t);

  /* Full: refused, and a key stored already answered "again" */

  t = msgt_new(600, 300);
  assert_int_equal(msgt_run(t, g_dfull), 0);
  assert_true(t->sends > 1);
  assert_true(t->change.full);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_take
 *
 * Description:
 *   A transport takes its queue: the oldest first, one for each credit
 *   and none without; each written as sending before it goes; statuses
 *   reported, a failure with its reason, an unknown message not found,
 *   another connection refused; a send taken at once; after a restart
 *   the one left sending is not known to be sent.
 *
 ****************************************************************************/

static void test_messages_take(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);

  assert_int_equal(msgt_run(t, g_take), 0);
  assert_int_equal(msgt_run(t, g_take_again), 0);
  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_full
 *
 * Description:
 *   A store whose messages are all queued, which never go to make room:
 *   once over its limit, it refuses more, and the topic says it is full.
 *
 ****************************************************************************/

static void test_messages_full(void **state)
{
  FAR struct msgt_s *t = msgt_new(600, 300);

  assert_int_equal(msgt_run(t, g_full), 0);
  assert_true(t->sends > 1);

  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_empty
 *
 * Description:
 *   A conversation whose every message was deleted, its removal not done
 *   before a restart: removed at start, its file with it.
 *
 ****************************************************************************/

static void test_messages_empty(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  FAR struct store_write_s *w = calloc(1, sizeof(*w));
  pnut_messages_message_record_t m;
  struct store_s store;
  uint64_t ids[3];
  uint64_t c = 0;
  struct stat st;
  char path[160];
  int i;

  assert_non_null(w);
  store_init(&store, t->store, t->limit, t->segmax);
  assert_int_equal(store_load(&store), 0);
  for (i = 0; i < 3; i++)
    {
      memset(&m, 0, sizeof(m));
      m.out    = true;
      m.status = PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
      strlcpy(m.text, "to be deleted", sizeof(m.text));
      assert_int_equal(store_plan_message(&store, "sms", "+1", NULL, NULL,
                                          &m, w), 0);
      store_write_run(w);
      assert_int_equal(store_commit(&store, w), 0);
      ids[i] = w->message;
      c = w->conversation;
    }

  for (i = 0; i < 3; i++)
    {
      assert_int_equal(store_plan_delete(&store, c, ids[i], w), 0);
      store_write_run(w);
      assert_int_equal(store_commit(&store, w), 0);
    }

  store_free(&store);
  free(w);

  snprintf(path, sizeof(path), "%s/%016x-%08x.log", t->store, 1, 1);
  assert_int_equal(stat(path, &st), 0);
  assert_int_equal(msgt_run(t, g_empty), 0);
  assert_int_equal(stat(path, &st), -1);

  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_stuck
 *
 * Description:
 *   A conversation of deleted messages whose file cannot be removed (its
 *   directory read-only), and a store over its limit whose rewrite cannot
 *   be written (files limited to what the topic's last message takes, on
 *   the computer): Messages goes on answering,
 *   without reading the store again and again.  As root the directory
 *   does not stop the removal, and the first case passes all the same.
 *
 ****************************************************************************/

static void test_messages_stuck(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  FAR struct store_write_s *w = calloc(1, sizeof(*w));
  struct store_s store;
  struct rlimit rl;
  rlim_t was;
  uint64_t id;
  uint64_t c;

  assert_non_null(w);
  store_init(&store, t->store, t->limit, t->segmax);
  assert_int_equal(store_load(&store), 0);
  msgt_put(&store, w, PNUT_MESSAGES_MESSAGE_STATUS_QUEUED, 10, &id, &c);
  assert_int_equal(store_plan_delete(&store, c, id, w), 0);
  store_write_run(w);
  assert_int_equal(store_commit(&store, w), 0);
  store_free(&store);

  chmod(t->store, 0500);
  assert_int_equal(msgt_run(t, g_stuck), 0);
  chmod(t->store, 0700);
  msgt_free(t);

  t = msgt_new(200, STORE_SEGMENT_MAX);
  store_init(&store, t->store, 64 * 1024, t->segmax);
  assert_int_equal(store_load(&store), 0);
  msgt_put(&store, w, PNUT_MESSAGES_MESSAGE_STATUS_SENT, 10, &id, &c);
  msgt_put(&store, w, PNUT_MESSAGES_MESSAGE_STATUS_QUEUED, 1500, &id, &c);
  store_free(&store);
  free(w);

  signal(SIGXFSZ, SIG_IGN);
  assert_int_equal(getrlimit(RLIMIT_FSIZE, &rl), 0);
  was = rl.rlim_cur;
  rl.rlim_cur = sizeof(pnut_messages_change_t);
  assert_true(rl.rlim_cur < 1500);
  assert_int_equal(setrlimit(RLIMIT_FSIZE, &rl), 0);
  assert_int_equal(msgt_run(t, g_stuck), 0);
  rl.rlim_cur = was;
  assert_int_equal(setrlimit(RLIMIT_FSIZE, &rl), 0);
  signal(SIGXFSZ, SIG_DFL);
  assert_true(t->change.full);

  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_retry
 *
 * Description:
 *   A store with a segment that cannot be read (here a directory in its
 *   place) fails requests, and is read again by itself once it can be.
 *
 ****************************************************************************/

static void test_messages_retry(void **state)
{
  FAR struct msgt_s *t = msgt_new(64 * 1024, STORE_SEGMENT_MAX);
  char path[160];

  assert_int_equal(mkdir(t->store, 0700), 0);
  snprintf(path, sizeof(path), "%s/%016x-%08x.log", t->store, 1, 1);
  assert_int_equal(mkdir(path, 0700), 0);
  assert_int_equal(msgt_run(t, g_retry), 0);

  msgt_free(t);
}

/****************************************************************************
 * Name: test_messages_unfull
 *
 * Description:
 *   A full store whose messages are deleted: room is made, the topic says
 *   it is no longer full, and a message goes in again.
 *
 ****************************************************************************/

static void test_messages_unfull(void **state)
{
  FAR struct msgt_s *t = msgt_new(600, 300);

  assert_int_equal(msgt_run(t, g_unfull), 0);
  assert_false(t->change.full);

  msgt_free(t);
}

/* Who may read, send and delete: the system UI, the Messages app (RFC
 * 0037: apps are programs of their own), the developer's shell; no other
 * service
 */

static void test_messages_callers(void **state)
{
  assert_true(messages_caller("ui", false));
  assert_true(messages_caller("org.pnut.messages", false));
  assert_true(messages_caller("", true));
  assert_false(messages_caller("telephony", false));
  assert_false(messages_caller("org.example.notes", false));
  assert_false(messages_caller("", false));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_messages_notify),
    cmocka_unit_test(test_messages_notify_resync),
    cmocka_unit_test(test_messages_notify_resync_cap),
    cmocka_unit_test(test_messages_notify_resync_newest),
    cmocka_unit_test(test_messages_notify_failed_many),
    cmocka_unit_test(test_messages_notify_busy),
    cmocka_unit_test(test_messages_notify_away),
    cmocka_unit_test(test_messages_notify_busy_away),
    cmocka_unit_test(test_messages_notify_full),
    cmocka_unit_test_setup_teardown(test_messages_notify_full_polish,
                                    nf_polish_setup, nf_polish_teardown),
    cmocka_unit_test(test_messages_notify_full_busy),
    cmocka_unit_test(test_messages_notify_failed),
    cmocka_unit_test(test_messages_notify_failed_away),
    cmocka_unit_test(test_messages_notify_failed_read),
    cmocka_unit_test(test_messages_notify_busy_join),
    cmocka_unit_test(test_messages_notify_unreadable),
    cmocka_unit_test(test_messages_notify_busy_failed),
    cmocka_unit_test(test_messages_life),
    cmocka_unit_test(test_messages_long),
    cmocka_unit_test(test_messages_transport),
    cmocka_unit_test(test_messages_take),
    cmocka_unit_test(test_messages_full),
    cmocka_unit_test(test_messages_unfull),
    cmocka_unit_test(test_messages_retry),
    cmocka_unit_test(test_messages_empty),
    cmocka_unit_test(test_messages_stuck),
    cmocka_unit_test(test_messages_callers),
  };

  return cmocka_run_group_tests_name("messages", tests, NULL, NULL);
}
