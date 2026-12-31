/****************************************************************************
 * pnut-os/tests/unit/test_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Messages' store (RFC 0029): records framed and checked; messages,
 * statuses, marks of read and deletions written and read back after a
 * restart; a cut tail cut back; segments; room made; a conversation
 * removed; group conversations and what is said of one; a store from
 * before them read as it is, and one from now read by the firmware of then
 * (its records are tests/proto/pnut/test/messages1.proto's).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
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

#include <pb_decode.h>
#include <pb_encode.h>

#include "pnut/test/messages1.pb.h"

#include "store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define S_LIMIT   (64 * 1024)

/* A mesh's transport, and a node's id there: 64 letters, made up */

#define MESH      "org.example.mesh"
#define NODE      "0123456789abcdef0123456789abcdef" \
                  "fedcba9876543210fedcba9876543210"

#define DELIVERED     PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED
#define ACKNOWLEDGED  PNUT_MESSAGES_MESSAGE_RECEIPT_ACKNOWLEDGED
#define REPEATED      PNUT_MESSAGES_MESSAGE_RECEIPT_REPEATED

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct st_s
{
  struct store_s store;
  struct store_write_s w;
  struct store_read_s r;
  char dir[64];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void st_clean(FAR const char *dir)
{
  char path[64 + 256 + 2];
  struct dirent *de;
  DIR *d;

  d = opendir(dir);
  if (d == NULL)
    {
      return;
    }

  while ((de = readdir(d)) != NULL)
    {
      if (de->d_name[0] != '.' &&
          snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) <
          (int)sizeof(path))
        {
          unlink(path);
        }
    }

  closedir(d);
  rmdir(dir);
}

static FAR struct st_s *st_new(uint64_t limit, uint32_t segmax)
{
  FAR struct st_s *s = calloc(1, sizeof(*s));

  assert_non_null(s);
  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-store-%d", getpid());
  st_clean(s->dir);
  store_init(&s->store, s->dir, limit, segmax);
  assert_int_equal(store_load(&s->store), 0);
  return s;
}

static void st_free(FAR struct st_s *s)
{
  store_free(&s->store);
  st_clean(s->dir);
  free(s);
}

/* The store read again from its files, as after a restart */

static void st_reload(FAR struct st_s *s)
{
  struct store_s fresh;

  store_init(&fresh, s->dir, s->store.limit, s->store.segmax);
  assert_int_equal(store_load(&fresh), 0);
  store_move(&s->store, &fresh);
}

/* A change written and committed, as the module does */

static int st_run(FAR struct st_s *s, int ret)
{
  if (ret < 0)
    {
      return ret;
    }

  store_write_run(&s->w);
  store_commit(&s->store, &s->w);
  return s->w.ret;
}

static int st_message(FAR struct st_s *s, FAR const char *transport,
                      FAR const char *peer, FAR const char *text, bool out,
                      FAR const char *key)
{
  pnut_messages_message_record_t m;

  memset(&m, 0, sizeof(m));
  m.out    = out;
  m.stored = 1000;
  m.status = out ? PNUT_MESSAGES_MESSAGE_STATUS_QUEUED :
                   PNUT_MESSAGES_MESSAGE_STATUS_UNREAD;
  strlcpy(m.text, text, sizeof(m.text));
  strlcpy(m.key, key != NULL ? key : "", sizeof(m.key));
  return st_run(s, store_plan_message(&s->store, transport, peer, NULL,
                                      NULL, &m, &s->w));
}

/* A conversation's page of messages, read as the module does */

static void st_page(FAR struct st_s *s, uint64_t conversation,
                    uint64_t after, FAR pnut_messages_page_t *page)
{
  bool more;

  assert_int_equal(store_plan_page(&s->store, conversation, after, &s->r,
                                   &more), 0);
  store_read_run(&s->r);
  assert_int_equal(s->r.ret, 0);
  assert_int_equal(store_page(&s->store, &s->r, page), 0);
  page->more = more;
}

static off_t st_size(FAR const char *path)
{
  struct stat st;

  return stat(path, &st) == 0 ? st.st_size : -1;
}

/* The segments' files, and others but the next ids' */

static int st_files(FAR const char *dir)
{
  struct dirent *de;
  int n = 0;
  DIR *d;

  d = opendir(dir);
  assert_non_null(d);
  while ((de = readdir(d)) != NULL)
    {
      n += de->d_name[0] != '.' && strcmp(de->d_name, STORE_IDS) != 0;
    }

  closedir(d);
  return n;
}

/****************************************************************************
 * Name: test_store_frame
 *
 * Description:
 *   A record framed and read back; one cut short, or changed, is not.
 *
 ****************************************************************************/

static void test_store_frame(void **state)
{
  pnut_messages_record_t rec;
  pnut_messages_record_t back;
  uint8_t buf[STORE_FRAME_MAX];
  int n;

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_MESSAGES_RECORD_MESSAGE_TAG;
  rec.kind.message.id = 7;
  strlcpy(rec.kind.message.text, "Hello, zażółć",
          sizeof(rec.kind.message.text));

  n = store_frame(&rec, buf, sizeof(buf));
  assert_true(n > 6);
  assert_int_equal(store_unframe(buf, (size_t)n, &back), n);
  assert_int_equal(back.which_kind, PNUT_MESSAGES_RECORD_MESSAGE_TAG);
  assert_int_equal(back.kind.message.id, 7);
  assert_string_equal(back.kind.message.text, "Hello, zażółć");

  assert_int_equal(store_unframe(buf, (size_t)n - 1, &back), -EAGAIN);
  buf[4] ^= 0x40;
  assert_int_equal(store_unframe(buf, (size_t)n, &back), -EINVAL);
  assert_int_equal(store_frame(&rec, buf, 8), -E2BIG);
}

/****************************************************************************
 * Name: test_store_messages
 *
 * Description:
 *   Messages in two conversations, the newest first; one delivered twice
 *   stored once; read in pages, newest first; all of it the same after a
 *   restart.
 *
 ****************************************************************************/

static void test_store_messages(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  pnut_messages_conversations_t convs;
  pnut_messages_page_t page;
  uint64_t a;
  uint64_t b;
  int pass;

  assert_int_equal(st_message(s, "sms", "+1", "first", false, "k1"), 0);
  a = s->w.conversation;
  assert_int_equal(st_message(s, "sms", "+2", "other", false, "k2"), 0);
  b = s->w.conversation;
  assert_int_equal(st_message(s, "sms", "+1", "second", false, "k3"), 0);
  assert_int_equal(st_message(s, "sms", "+1", "third, going out", true,
                              NULL), 0);
  assert_true(a != b);

  /* The same key in its conversation: stored once */

  assert_int_equal(st_message(s, "sms", "+1", "again", false, "k1"),
                   -EEXIST);

  for (pass = 0; pass < 2; pass++)
    {
      assert_int_equal(store_conversations(&s->store, 0, NULL, NULL,
                                           &convs), 0);
      assert_int_equal(convs.conversations_count, 2);
      assert_int_equal(convs.conversations[0].id, a);
      assert_int_equal(convs.conversations[0].count, 3);
      assert_int_equal(convs.conversations[0].unread, 2);
      assert_string_equal(convs.conversations[0].latest,
                          "third, going out");
      assert_int_equal(convs.conversations[1].id, b);
      assert_int_equal(convs.conversations[1].unread, 1);
      assert_int_equal(store_unread(&s->store), 3);

      st_page(s, a, 0, &page);
      assert_int_equal(page.messages_count, 2);
      assert_true(page.more);
      assert_string_equal(page.messages[0].text, "third, going out");
      assert_true(page.messages[0].out);
      assert_int_equal(page.messages[0].status,
                       PNUT_MESSAGES_MESSAGE_STATUS_QUEUED);
      assert_string_equal(page.messages[1].text, "second");

      st_page(s, a, page.messages[1].id, &page);
      assert_int_equal(page.messages_count, 1);
      assert_false(page.more);
      assert_string_equal(page.messages[0].text, "first");

      st_reload(s);
    }

  /* Ids go on after a restart */

  assert_int_equal(st_message(s, "sms", "+2", "later", false, "k4"), 0);
  assert_int_equal(store_conversations(&s->store, 0, NULL, NULL, &convs),
                   0);
  assert_int_equal(convs.conversations[0].id, b);

  st_free(s);
}

/****************************************************************************
 * Name: test_store_statuses
 *
 * Description:
 *   Statuses, a reason, marks of read and deletions survive a restart; a
 *   message left sending is not known to be sent; the newest deleted, the
 *   conversation's newest text is read again.
 *
 ****************************************************************************/

static void test_store_statuses(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  pnut_messages_conversations_t convs;
  pnut_messages_page_t page;
  FAR struct store_conv_s *conv;
  uint64_t c;
  uint64_t in;
  uint64_t sent;
  uint64_t sending;
  uint64_t failed;

  assert_int_equal(st_message(s, "sms", "+1", "in", false, "k1"), 0);
  c  = s->w.conversation;
  in = s->w.message;
  assert_int_equal(st_message(s, "sms", "+1", "sent", true, NULL), 0);
  sent = s->w.message;
  assert_int_equal(st_message(s, "sms", "+1", "sending", true, NULL), 0);
  sending = s->w.message;
  assert_int_equal(st_message(s, "sms", "+1", "failed", true, NULL), 0);
  failed = s->w.message;

  assert_int_equal(st_run(s, store_plan_status(&s->store, sent,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT, 0, "", &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_status(&s->store, sending,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENDING, 0, "", &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_status(&s->store, failed,
                   PNUT_MESSAGES_MESSAGE_STATUS_FAILED, 0, "no network",
                   &s->w)), 0);
  assert_int_equal(store_plan_status(&s->store, sent,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT, 0, "", &s->w),
                   -EALREADY);
  assert_int_equal(store_plan_status(&s->store, 999,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT, 0, "", &s->w),
                   -ENOENT);

  assert_int_equal(st_run(s, store_plan_read(&s->store, c, 0, &s->w)), 0);
  assert_int_equal(store_plan_read(&s->store, c, 0, &s->w), -EALREADY);

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_non_null(conv);
  assert_int_equal(conv->unread, 0);
  assert_int_equal(store_msg(conv, in)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_READ);
  assert_int_equal(store_msg(conv, sent)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT);
  assert_int_equal(store_msg(conv, sending)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED);
  assert_int_equal(store_msg(conv, failed)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_FAILED);
  assert_string_equal(store_reason(&s->store, failed), "no network");

  st_page(s, c, 0, &page);
  assert_string_equal(page.messages[0].reason, "no network");

  /* The newest deleted: its text is read again from the one before */

  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, failed,
                                               &s->w)), 0);
  assert_int_equal(store_plan_delete(&s->store, c, failed, &s->w),
                   -ENOENT);
  conv = store_find(&s->store, c);
  assert_true(conv->stale);
  assert_int_equal(store_plan_latest(&s->store, c, &s->r), 0);
  store_read_run(&s->r);
  store_latest(&s->store, &s->r);
  assert_string_equal(store_find(&s->store, c)->latest, "sending");
  assert_string_equal(store_reason(&s->store, failed), "");

  st_reload(s);
  assert_int_equal(store_conversations(&s->store, 0, NULL, NULL, &convs),
                   0);
  assert_int_equal(convs.conversations[0].count, 3);
  assert_string_equal(convs.conversations[0].latest, "sending");

  st_free(s);
}

/****************************************************************************
 * Name: test_store_cut
 *
 * Description:
 *   A segment whose last record a reset cut short is cut back to its last
 *   whole record; a rewrite's temporary file and an empty segment are
 *   removed; a file with no head is left aside.
 *
 ****************************************************************************/

static void test_store_cut(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  char path[STORE_PATH_MAX + 8];
  char other[STORE_PATH_MAX];
  off_t whole;
  int fd;

  assert_int_equal(st_message(s, "sms", "+1", "kept", false, "k1"), 0);
  strlcpy(path, s->w.path, sizeof(path));
  whole = st_size(path);

  fd = open(path, O_WRONLY | O_APPEND);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\x40\x00\x12\x34", 4), 4);
  close(fd);

  snprintf(other, sizeof(other), "%s/%016x-%08x.log", s->dir, 0x77, 1);
  fd = open(other, O_WRONLY | O_CREAT, 0600);
  close(fd);
  strlcat(path, ".new", sizeof(path));
  fd = open(path, O_WRONLY | O_CREAT, 0600);
  close(fd);
  snprintf(other, sizeof(other), "%s/%016x-%08x.log", s->dir, 0x78, 1);
  fd = open(other, O_WRONLY | O_CREAT, 0600);
  assert_int_equal(write(fd, "garbage garbage", 15), 15);
  close(fd);

  st_reload(s);
  assert_int_equal(s->store.cut, 1);
  assert_int_equal(s->store.bad, 1);
  path[strlen(path) - 4] = '\0';
  assert_int_equal(st_size(path), whole);
  assert_int_equal(st_files(s->dir), 2);    /* The segment and the bad */
  assert_int_equal(store_unread(&s->store), 1);

  /* A new message goes on after the whole record */

  assert_int_equal(st_message(s, "sms", "+1", "after", false, "k2"), 0);
  st_reload(s);
  assert_int_equal(s->store.cut, 0);
  assert_int_equal(store_unread(&s->store), 2);

  st_free(s);
}

/****************************************************************************
 * Name: test_store_segments
 *
 * Description:
 *   A conversation's log in segments, each with its head; read back
 *   across them; a status written in a later segment than its message.
 *
 ****************************************************************************/

static void test_store_segments(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, 300);
  pnut_messages_page_t page;
  FAR struct store_conv_s *conv;
  char text[64];
  uint64_t first;
  uint64_t c;
  int i;

  assert_int_equal(st_message(s, "sms", "+1", "message 0, going out",
                              true, NULL), 0);
  c     = s->w.conversation;
  first = s->w.message;
  for (i = 1; i < 20; i++)
    {
      snprintf(text, sizeof(text), "message %d, a little longer", i);
      assert_int_equal(st_message(s, "sms", "+1", text, false, NULL), 0);
    }

  conv = store_find(&s->store, c);
  assert_true(conv->nsegs >= 3);
  assert_int_equal(st_run(s, store_plan_status(&s->store, first,
                   PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED, 0, "", &s->w)),
                   0);
  assert_true(s->w.segment > 1);

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_true(conv->nsegs >= 3);
  assert_int_equal(conv->count, 20);
  assert_int_equal(store_msg(conv, first)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED);
  assert_int_equal(st_files(s->dir), (int)conv->nsegs);
  assert_true(conv->segs[0].size <= 300);

  st_page(s, c, 0, &page);
  assert_string_equal(page.messages[0].text, "message 19, a little longer");

  st_free(s);
}

/****************************************************************************
 * Name: test_store_room
 *
 * Description:
 *   Over its limit, the store refuses a message; room is made a segment
 *   at a time, oldest first, without the messages read or done with;
 *   unread and queued ones stay, with a status written in another
 *   segment; a conversation left empty is the caller's to remove.
 *
 ****************************************************************************/

static void test_store_room(void **state)
{
  FAR struct st_s *s = st_new(1200, 400);
  struct store_rewrite_s rw;
  struct store_remove_s rm;
  FAR struct store_conv_s *conv;
  uint64_t queued;
  uint64_t c;
  uint64_t d;
  int i;
  int ret;

  /* An outgoing message, still queued; read ones after it */

  assert_int_equal(st_message(s, "sms", "+1", "queued, stays", true, NULL),
                   0);
  c      = s->w.conversation;
  queued = s->w.message;
  for (i = 0; i < 6; i++)
    {
      ret = st_message(s, "sms", "+1", "read, may go when room is needed",
                       false, NULL);
      assert_int_equal(ret, 0);
    }

  assert_int_equal(st_run(s, store_plan_status(&s->store, queued,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENDING, 0, "", &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_read(&s->store, c, 0, &s->w)), 0);

  /* Another conversation, all read, then one unread */

  assert_int_equal(st_message(s, "sms", "+2", "read too", false, NULL), 0);
  d = s->w.conversation;
  assert_int_equal(st_run(s, store_plan_read(&s->store, d, 0, &s->w)), 0);

  while ((ret = st_message(s, "sms", "+3", "unread, stays", false, NULL))
         == 0)
    {
    }

  assert_int_equal(ret, -ENOSPC);

  /* Room made while over the limit, as the module does after the
   * delivery that passed it: here with a limit nothing meets, so that
   * every message that may go goes
   */

  s->store.limit = 1;
  for (i = 0; (ret = store_plan_room(&s->store, &rw)) == 0; i++)
    {
      assert_true(i < 50);
      store_rewrite_run(&rw);
      assert_int_equal(rw.ret, 0);
      store_rewritten(&s->store, &rw);
    }

  assert_int_equal(ret, -ENOSPC);

  /* The queued message stays, its status with it */

  conv = store_find(&s->store, c);
  assert_non_null(conv);
  assert_int_equal(conv->count, 1);
  assert_int_equal(store_msg(conv, queued)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENDING);

  /* The conversation with nothing left goes */

  conv = store_find(&s->store, d);
  assert_non_null(conv);
  assert_int_equal(conv->nmsgs, 0);
  assert_int_equal(store_plan_remove(&s->store, d, &rm), 0);
  store_remove_run(&rm);
  assert_int_equal(rm.ret, 0);
  store_removed(&s->store, &rm);
  assert_null(store_find(&s->store, d));

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_non_null(conv);
  assert_int_equal(conv->count, 1);
  assert_int_equal(store_msg(conv, queued)->status,
                   PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED);
  assert_null(store_find(&s->store, d));
  assert_true(store_unread(&s->store) > 0);

  st_free(s);
}

/****************************************************************************
 * Name: test_store_broken
 *
 * Description:
 *   A write that failed and was not cut back leaves bytes after the last
 *   whole record: the next write cuts them off first, so no record
 *   follows a broken one.  A directory's name too long is refused.
 *
 ****************************************************************************/

static void test_store_broken(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  struct store_s longdir;
  char path[STORE_PATH_MAX];
  char dir[STORE_DIR_MAX + 8];
  int fd;

  assert_int_equal(st_message(s, "sms", "+1", "first", false, "k1"), 0);
  strlcpy(path, s->w.path, sizeof(path));
  fd = open(path, O_WRONLY | O_APPEND);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\x30\x00\x12\x34\x56", 5), 5);
  close(fd);

  assert_int_equal(st_message(s, "sms", "+1", "second", false, "k2"), 0);
  assert_int_equal(st_message(s, "sms", "+1", "third", false, "k3"), 0);
  st_reload(s);
  assert_int_equal(s->store.cut, 0);
  assert_int_equal(store_find(&s->store, s->w.conversation)->count, 3);

  memset(dir, 'd', sizeof(dir) - 1);
  dir[0] = '/';
  dir[sizeof(dir) - 1] = '\0';
  store_init(&longdir, dir, S_LIMIT, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&longdir), -ENAMETOOLONG);
  store_free(&longdir);

  st_free(s);
}

/****************************************************************************
 * Name: test_store_records
 *
 * Description:
 *   Statuses and deletions written in later segments than their messages
 *   go once their messages have gone: making room empties the
 *   conversation, and every segment with it.
 *
 ****************************************************************************/

static void test_store_records(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, 400);
  struct store_rewrite_s rw;
  FAR struct store_conv_s *conv;
  uint64_t ids[12];
  uint64_t c = 0;
  int ret;
  int i;

  for (i = 0; i < 12; i++)
    {
      assert_int_equal(st_message(s, "sms", "+1", "going out, then sent",
                                  true, NULL), 0);
      ids[i] = s->w.message;
      c = s->w.conversation;
    }

  for (i = 0; i < 12; i++)
    {
      assert_int_equal(st_run(s, store_plan_status(&s->store, ids[i],
                       PNUT_MESSAGES_MESSAGE_STATUS_SENT, 0, "", &s->w)), 0);
    }

  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, ids[3],
                                               &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, ids[7],
                                               &s->w)), 0);

  s->store.limit = 1;
  for (i = 0; (ret = store_plan_room(&s->store, &rw)) == 0; i++)
    {
      assert_true(i < 50);
      store_rewrite_run(&rw);
      assert_int_equal(rw.ret, 0);
      store_rewritten(&s->store, &rw);
    }

  /* Nothing left: within any limit */

  assert_int_equal(ret, -EALREADY);
  conv = store_find(&s->store, c);
  assert_non_null(conv);
  assert_int_equal(conv->nmsgs, 0);
  assert_int_equal(conv->nsegs, 0);
  assert_int_equal(s->store.bytes, 0);
  assert_int_equal(st_files(s->dir), 0);

  st_free(s);
}

/****************************************************************************
 * Name: test_store_ids
 *
 * Description:
 *   A conversation read, the messages of its second segment deleted and
 *   compacted away, the read record kept there: after a restart, ids go
 *   on from the highest given, and a new message is not covered by the
 *   read record.  The conversation removed whole, its files with it:
 *   after a restart, neither its messages' ids nor its own are given
 *   again.
 *
 ****************************************************************************/

static void test_store_ids(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, 6000);
  FAR struct store_conv_s *conv;
  struct store_rewrite_s rw;
  uint64_t gone[160];
  uint64_t newest = 0;
  uint64_t c = 0;
  uint32_t last;
  uint32_t i;
  int n = 0;

  for (i = 0; i < 160; i++)
    {
      assert_int_equal(st_message(s, "sms", "+1",
                                  "a message long enough to count, read "
                                  "and deleted", false, NULL), 0);
      newest = s->w.message;
      c = s->w.conversation;
    }

  assert_int_equal(st_run(s, store_plan_read(&s->store, c, 0, &s->w)), 0);
  conv = store_find(&s->store, c);
  assert_true(conv->nsegs >= 2);
  last = conv->segs[conv->nsegs - 1].number;
  for (i = 0; i < conv->nmsgs; i++)
    {
      if (conv->msgs[i].segment == last)
        {
          gone[n++] = conv->msgs[i].id;
        }
    }

  for (i = 0; i < (uint32_t)n; i++)
    {
      assert_int_equal(st_run(s, store_plan_delete(&s->store, c, gone[i],
                                                   &s->w)), 0);
    }

  /* The segment rewritten: its head and the read record, which covers
   * messages in the first
   */

  assert_int_equal(store_plan_compact(&s->store, &rw), 0);
  assert_int_equal(rw.segment, last);
  store_rewrite_run(&rw);
  assert_int_equal(rw.ret, 0);
  assert_true(rw.size > 0);
  store_rewritten(&s->store, &rw);

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->read, newest);
  assert_true(s->store.next_msg > newest);
  assert_int_equal(st_message(s, "sms", "+1", "new", false, NULL), 0);
  assert_true(s->w.message > newest);
  assert_int_equal(store_find(&s->store, c)->unread, 1);
  st_reload(s);
  assert_int_equal(store_find(&s->store, c)->unread, 1);

  /* The conversation removed: its files go, the next ids stay */

  {
    struct store_remove_s rm;
    uint64_t next = s->store.next_msg;

    assert_int_equal(store_plan_remove(&s->store, c, &rm), 0);
    store_remove_run(&rm);
    assert_int_equal(rm.ret, 0);
    store_removed(&s->store, &rm);
    assert_int_equal(st_files(s->dir), 0);

    st_reload(s);
    assert_int_equal(s->store.nconvs, 0);
    assert_int_equal(s->store.next_msg, next);
    assert_true(s->store.next_conv > c);
  }

  st_free(s);
}

/****************************************************************************
 * Name: test_store_aside
 *
 * Description:
 *   A segment that cannot be read fails the load; asked to, the load sets
 *   it aside, renamed and kept, and the rest of the store loads.  One of
 *   the same name later is set aside beside it, never over it.
 *
 ****************************************************************************/

static void test_store_aside(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  struct store_s fresh;
  char path[STORE_PATH_MAX];
  char aside[STORE_PATH_MAX + sizeof(STORE_ASIDE) + 1];
  uint64_t bad;
  int fd;

  assert_int_equal(st_message(s, "sms", "+1", "kept", false, NULL), 0);
  assert_int_equal(st_message(s, "sms", "+2", "unreadable", false, NULL),
                   0);
  bad = s->w.conversation;
  snprintf(path, sizeof(path), "%s/%016" PRIx64 "-%08" PRIx32 ".log",
           s->dir, bad, (uint32_t)1);
  assert_int_equal(chmod(path, 0), 0);

  if (access(path, R_OK) == 0)
    {
      chmod(path, 0600);          /* Run as root: nothing is unreadable */
      st_free(s);
      skip();
    }

  store_init(&fresh, s->dir, s->store.limit, s->store.segmax);
  assert_true(store_load(&fresh) < 0);
  store_free(&fresh);

  store_init(&fresh, s->dir, s->store.limit, s->store.segmax);
  fresh.set_aside = true;
  assert_int_equal(store_load(&fresh), 0);
  assert_int_equal(fresh.aside, 1);
  assert_int_equal(fresh.nconvs, 1);

  /* The newest conversation and message ids, unread, never given again:
   * also at the next start, which reads no set-aside file
   */

  assert_true(fresh.next_conv > bad);
  assert_true(fresh.next_msg >= s->store.next_msg);
  store_free(&fresh);
  store_init(&fresh, s->dir, s->store.limit, s->store.segmax);
  assert_int_equal(store_load(&fresh), 0);
  assert_true(fresh.next_conv > bad);
  assert_true(fresh.next_msg >= s->store.next_msg);
  store_free(&fresh);

  snprintf(aside, sizeof(aside), "%s" STORE_ASIDE, path);
  assert_int_equal(access(path, F_OK), -1);
  assert_int_equal(access(aside, F_OK), 0);

  /* Another unreadable file of that name: beside the first */

  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "x", 1), 1);
  close(fd);
  store_init(&fresh, s->dir, s->store.limit, s->store.segmax);
  fresh.set_aside = true;
  assert_int_equal(store_load(&fresh), 0);
  assert_int_equal(fresh.aside, 1);
  assert_int_equal(fresh.nconvs, 1);
  store_free(&fresh);
  assert_int_equal(access(path, F_OK), -1);
  assert_int_equal(chmod(aside, 0600), 0);    /* The first, kept */
  snprintf(aside, sizeof(aside), "%s" STORE_ASIDE "1", path);
  assert_int_equal(access(aside, F_OK), 0);
  assert_int_equal(unlink(aside), 0);

  st_reload(s);
  assert_int_equal(s->store.nconvs, 1);
  st_free(s);
}

/****************************************************************************
 * Name: test_store_compact
 *
 * Description:
 *   A segment mostly of deleted messages is rewritten without them, the
 *   others kept as they were, also after a restart.
 *
 ****************************************************************************/

static void test_store_compact(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  struct store_rewrite_s rw;
  pnut_messages_page_t page;
  uint64_t ids[60];
  uint64_t before;
  uint64_t c = 0;
  int i;

  for (i = 0; i < 60; i++)
    {
      assert_int_equal(st_message(s, "sms", "+1",
                                  "a message long enough to count, kept or "
                                  "deleted", false, NULL), 0);
      ids[i] = s->w.message;
      c = s->w.conversation;
    }

  /* Over STORE_COMPACT_MIN, with nothing deleted: nothing to compact,
   * also as loaded again
   */

  for (i = 0; i < 100; i++)
    {
      assert_int_equal(st_message(s, "sms", "+2",
                                  "another conversation's message, which "
                                  "stays", false, NULL), 0);
    }

  assert_true(store_find_peer(&s->store, "sms", "+2")->segs[0].size >=
              STORE_COMPACT_MIN);
  assert_int_equal(store_plan_compact(&s->store, &rw), -EALREADY);
  st_reload(s);
  assert_int_equal(store_plan_compact(&s->store, &rw), -EALREADY);
  for (i = 0; i < 45; i++)
    {
      assert_int_equal(st_run(s, store_plan_delete(&s->store, c, ids[i],
                                                   &s->w)), 0);
    }

  before = store_find(&s->store, c)->segs[0].size;
  assert_int_equal(store_plan_compact(&s->store, &rw), 0);
  store_rewrite_run(&rw);
  assert_int_equal(rw.ret, 0);
  store_rewritten(&s->store, &rw);
  assert_true(store_find(&s->store, c)->segs[0].size < before / 2);
  assert_int_equal(store_find(&s->store, c)->nmsgs, 15);
  assert_int_equal(store_find(&s->store, c)->count, 15);
  assert_int_equal(store_plan_compact(&s->store, &rw), -EALREADY);

  st_reload(s);
  assert_int_equal(store_find(&s->store, c)->count, 15);
  st_page(s, c, 0, &page);
  assert_int_equal(page.messages[0].id, ids[59]);

  st_free(s);
}

/* A message delivered into a conversation of a mesh, with all a transport
 * can say
 */

static int st_deliver(FAR struct st_s *s, FAR const char *peer,
                      FAR const pnut_messages_about_t *about,
                      FAR const char *sender, FAR const char *text,
                      FAR const char *key)
{
  pnut_messages_message_record_t m;

  memset(&m, 0, sizeof(m));
  m.stored       = 1000;
  m.sent         = 900;
  m.status       = PNUT_MESSAGES_MESSAGE_STATUS_UNREAD;
  m.has_hops     = true;
  m.hops         = 2;
  m.has_rssi_dbm = true;
  m.rssi_dbm     = -97;
  m.has_snr_cdb  = true;
  m.snr_cdb      = -650;
  strlcpy(m.text, text, sizeof(m.text));
  strlcpy(m.key, key, sizeof(m.key));
  return st_run(s, store_plan_message(&s->store, MESH, peer, about, sender,
                                      &m, &s->w));
}

/* The frame at the start of buf as the firmware from before group
 * conversations reads it, with its own records and its own longest one:
 * its size, or negative where that firmware would cut the segment
 */

static int st_unframe1(FAR const uint8_t *buf, size_t len,
                       FAR pnut_test_messages1_record_t *rec)
{
  pb_istream_t stream;
  size_t n = (size_t)buf[0] | ((size_t)buf[1] << 8);

  if (n > PNUT_TEST_MESSAGES1_RECORD_SIZE || n + 6 > len)
    {
      return -EINVAL;
    }

  memset(rec, 0, sizeof(*rec));
  stream = pb_istream_from_buffer(buf + 2, n);
  return pb_decode(&stream, PNUT_TEST_MESSAGES1_RECORD_FIELDS, rec) ?
         (int)(n + 6) : -EINVAL;
}

/* A record of that firmware's, framed: its CRC by the store's own code,
 * whose framing is the same
 */

static size_t st_frame1(FAR const pnut_test_messages1_record_t *rec,
                        FAR uint8_t *buf)
{
  pb_ostream_t stream = pb_ostream_from_buffer(buf + 2, STORE_FRAME_MAX);
  uint32_t crc = 0xffffffff;
  size_t n;
  size_t i;
  int bit;

  assert_true(pb_encode(&stream, PNUT_TEST_MESSAGES1_RECORD_FIELDS, rec));
  n = stream.bytes_written;
  buf[0] = (uint8_t)n;
  buf[1] = (uint8_t)(n >> 8);
  for (i = 0; i < n + 2; i++)
    {
      crc ^= buf[i];
      for (bit = 0; bit < 8; bit++)
        {
          crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
        }
    }

  crc = ~crc;
  for (i = 0; i < 4; i++)
    {
      buf[n + 2 + i] = (uint8_t)(crc >> (8 * i));
    }

  return n + 6;
}

/* A segment's file into memory */

static size_t st_file(FAR struct st_s *s, uint64_t conversation,
                      uint32_t segment, FAR uint8_t *buf, size_t size,
                      FAR char *path)
{
  ssize_t n;
  int fd;

  snprintf(path, STORE_PATH_MAX, "%s/%016" PRIx64 "-%08" PRIx32 ".log",
           s->dir, conversation, segment);
  fd = open(path, O_RDONLY);
  assert_true(fd >= 0);
  n = read(fd, buf, size);
  assert_true(n > 0 && n < (ssize_t)size);
  close(fd);
  return (size_t)n;
}

/* The segment rewritten by that firmware, as it does to make room: each
 * record read and written with its own fields, and those of kinds it does
 * not know left out
 */

static void st_rewrite1(FAR struct st_s *s, uint64_t conversation,
                        uint32_t segment)
{
  static uint8_t in[32 * 1024];
  static uint8_t out[32 * 1024];
  pnut_test_messages1_record_t rec;
  char path[STORE_PATH_MAX];
  size_t len = st_file(s, conversation, segment, in, sizeof(in), path);
  size_t olen = 0;
  size_t pos;
  int fd;
  int n;

  for (pos = 0; pos < len; pos += (size_t)n)
    {
      n = st_unframe1(in + pos, len - pos, &rec);
      assert_true(n > 0);
      if (rec.which_kind != 0)
        {
          olen += st_frame1(&rec, out + olen);
        }
    }

  fd = open(path, O_WRONLY | O_TRUNC);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, out, olen), olen);
  close(fd);
}

/* A segment compacted, though little of it is deleted */

static void st_compact(FAR struct st_s *s, uint64_t conversation,
                       uint32_t segment)
{
  struct store_rewrite_s rw;
  FAR struct store_conv_s *conv = store_find(&s->store, conversation);
  uint32_t i;

  for (i = 0; i < conv->nsegs && conv->segs[i].number != segment; i++)
    {
    }

  assert_true(i < conv->nsegs);
  conv->segs[i].dead += 2 * STORE_COMPACT_MIN;
  conv->segs[i].size += 2 * STORE_COMPACT_MIN;
  s->store.bytes     += 2 * STORE_COMPACT_MIN;
  assert_int_equal(store_plan_compact(&s->store, &rw), 0);
  assert_int_equal(rw.segment, segment);
  store_rewrite_run(&rw);
  assert_int_equal(rw.ret, 0);
  store_rewritten(&s->store, &rw);
}

/****************************************************************************
 * Name: test_store_older
 *
 * Description:
 *   A store kept by the firmware from before group conversations is read
 *   as it is: messages both ways, a failure's reason, read up to one, one
 *   deleted, its key known.  An SMS's conversation goes on in the same
 *   records, byte for byte: that firmware, put back, finds nothing in them
 *   it does not know.
 *
 ****************************************************************************/

static void test_store_older(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  pnut_messages_about_t about;
  pnut_test_messages1_record_t rec;
  pnut_messages_message_record_t m;
  pnut_messages_page_t page;
  FAR struct store_conv_s *conv;
  uint8_t buf[8 * 1024];
  uint8_t again[STORE_FRAME_MAX];
  char path[STORE_PATH_MAX];
  size_t len = 0;
  size_t pos;
  int kinds[6];
  int fd;
  int n;

  assert_int_equal(STORE_RECORD_MAX, PNUT_TEST_MESSAGES1_RECORD_SIZE);

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_TEST_MESSAGES1_RECORD_HEAD_TAG;
  rec.kind.head.version      = 1;
  rec.kind.head.conversation = 3;
  rec.kind.head.next         = 20;
  strcpy(rec.kind.head.transport, "sms");
  strcpy(rec.kind.head.peer, "+10005550101");
  len += st_frame1(&rec, buf + len);

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_TEST_MESSAGES1_RECORD_MESSAGE_TAG;
  rec.kind.message.id     = 20;
  rec.kind.message.stored = 1000;
  rec.kind.message.sent   = 990;
  strcpy(rec.kind.message.text, "An older one");
  strcpy(rec.kind.message.key, "k20");
  len += st_frame1(&rec, buf + len);
  rec.kind.message.id = 21;
  strcpy(rec.kind.message.text, "Another, deleted");
  strcpy(rec.kind.message.key, "k21");
  len += st_frame1(&rec, buf + len);

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_TEST_MESSAGES1_RECORD_READ_TAG;
  rec.kind.read.id = 21;
  len += st_frame1(&rec, buf + len);

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_TEST_MESSAGES1_RECORD_DELETED_TAG;
  rec.kind.deleted.id = 21;
  len += st_frame1(&rec, buf + len);

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_TEST_MESSAGES1_RECORD_MESSAGE_TAG;
  rec.kind.message.id     = 22;
  rec.kind.message.out    = true;
  rec.kind.message.stored = 1001;
  rec.kind.message.status = PNUT_TEST_MESSAGES1_MESSAGE_STATUS_SENDING;
  strcpy(rec.kind.message.text, "An answer");
  len += st_frame1(&rec, buf + len);

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_TEST_MESSAGES1_RECORD_STATUS_TAG;
  rec.kind.status.id     = 22;
  rec.kind.status.status = PNUT_TEST_MESSAGES1_MESSAGE_STATUS_FAILED;
  strcpy(rec.kind.status.reason, "+CMS ERROR: 38");
  len += st_frame1(&rec, buf + len);

  snprintf(path, sizeof(path), "%s/%016x-%08x.log", s->dir, 3, 1);
  fd = open(path, O_WRONLY | O_CREAT, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, buf, len), len);
  close(fd);

  st_reload(s);
  assert_int_equal(s->store.cut, 0);
  assert_int_equal(s->store.bad, 0);
  assert_int_equal(s->store.nconvs, 1);
  conv = store_find_peer(&s->store, "sms", "+10005550101");
  assert_non_null(conv);
  assert_int_equal(conv->id, 3);
  assert_int_equal(conv->count, 2);
  assert_int_equal(conv->unread, 0);
  assert_false(conv->about.group);
  assert_false(conv->about.closed);
  assert_string_equal(conv->about.title, "");
  st_page(s, 3, 0, &page);
  assert_int_equal(page.messages_count, 2);
  assert_string_equal(page.messages[0].text, "An answer");
  assert_int_equal(page.messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_FAILED);
  assert_string_equal(page.messages[0].reason, "+CMS ERROR: 38");
  assert_string_equal(page.messages[1].text, "An older one");
  assert_int_equal(page.messages[1].sent, 990);
  assert_false(page.messages[1].has_hops);

  /* It goes on: what an SMS delivers says nothing of its conversation */

  memset(&about, 0, sizeof(about));
  memset(&m, 0, sizeof(m));
  m.stored = 2000;
  strcpy(m.text, "Delivered twice");
  strcpy(m.key, "k21");
  assert_int_equal(store_plan_message(&s->store, "sms", "+10005550101",
                                      &about, "", &m, &s->w), -EEXIST);
  strcpy(m.key, "k23");
  strcpy(m.text, "A new one");
  assert_int_equal(st_run(s, store_plan_message(&s->store, "sms",
                                                "+10005550101", &about, "",
                                                &m, &s->w)), 0);
  assert_int_equal(s->w.message, 23);
  assert_int_equal(st_message(s, "sms", "+10005550101", "A new answer",
                              true, NULL), 0);
  assert_int_equal(st_run(s, store_plan_status(&s->store, s->w.message,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT, 0, "", &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_read(&s->store, 3, 0, &s->w)), 0);
  assert_int_equal(st_message(s, "sms", "+10005550102", "To another", true,
                              NULL), 0);

  for (n = 3; n <= 4; n++)
    {
      memset(kinds, 0, sizeof(kinds));
      len = st_file(s, n, 1, buf, sizeof(buf), path);
      for (pos = 0; pos < len; )
        {
          int size = st_unframe1(buf + pos, len - pos, &rec);

          assert_true(size > 0);
          assert_true(rec.which_kind != 0);
          kinds[rec.which_kind]++;
          assert_int_equal(st_frame1(&rec, again), size);
          assert_memory_equal(again, buf + pos, size);
          pos += (size_t)size;
        }

      assert_int_equal(kinds[PNUT_TEST_MESSAGES1_RECORD_HEAD_TAG], 1);
      assert_int_equal(kinds[PNUT_TEST_MESSAGES1_RECORD_MESSAGE_TAG],
                       n == 3 ? 5 : 1);
    }

  st_free(s);
}

/****************************************************************************
 * Name: test_store_put_back
 *
 * Description:
 *   What a mesh's transport says, read by the firmware from before it: every
 *   record decodes there, a long peer and a long sender cut, the longest
 *   message there can be with every field at its longest too, so no
 *   segment is cut.  That firmware rewriting a segment loses what it does
 *   not know, in that segment alone: the whole peer is still known by the
 *   other, and the title.
 *
 ****************************************************************************/

static void test_store_put_back(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, 600);
  pnut_messages_about_t about;
  pnut_test_messages1_record_t rec;
  pnut_messages_message_record_t m;
  pnut_messages_page_t page;
  FAR struct store_conv_s *conv;
  static uint8_t buf[32 * 1024];
  char path[STORE_PATH_MAX];
  char text[STORE_TEXT_MAX + 1];
  char sender[65];
  char key[65];
  size_t len;
  size_t pos;
  uint64_t c;
  uint64_t longest;
  int about_seen = 0;
  int messages = 0;
  uint32_t i;
  int n;

  memset(&about, 0, sizeof(about));
  about.group  = true;
  about.public = true;
  strcpy(about.title, "#example");
  assert_int_equal(st_deliver(s, NODE, &about, "Ada Example", "one", "k1"),
                   0);
  c = s->w.conversation;
  strcpy(about.title, "#example, renamed");
  assert_int_equal(st_deliver(s, NODE, &about, NODE, "two", "k2"), 0);

  /* Every field at its longest: ids and times far off, a letter of two
   * bytes across the 32nd of the sender
   */

  s->store.next_msg = UINT64_MAX - 2;
  memset(text, 't', sizeof(text));
  text[sizeof(text) - 1] = '\0';
  memset(sender, 's', sizeof(sender));
  memcpy(sender + 31, "\xc4\x85", 2);
  sender[sizeof(sender) - 1] = '\0';
  memset(key, 'k', sizeof(key));
  key[sizeof(key) - 1] = '\0';
  memset(&m, 0, sizeof(m));
  m.stored       = -1;
  m.sent         = -1;
  m.has_hops     = true;
  m.hops         = UINT32_MAX;
  m.has_rssi_dbm = true;
  m.rssi_dbm     = INT32_MIN;
  m.has_snr_cdb  = true;
  m.snr_cdb      = INT32_MIN;
  strcpy(m.text, text);
  strcpy(m.key, key);
  assert_int_equal(st_run(s, store_plan_message(&s->store, MESH, NODE,
                                                &about, sender, &m,
                                                &s->w)), 0);
  longest = s->w.message;
  assert_int_equal(st_run(s, store_plan_read(&s->store, c, 0, &s->w)), 0);

  conv = store_find(&s->store, c);
  assert_true(conv->nsegs >= 2);
  for (i = 0; i < conv->nsegs; i++)
    {
      len = st_file(s, c, conv->segs[i].number, buf, sizeof(buf), path);
      for (pos = 0; pos < len; pos += (size_t)n)
        {
          n = st_unframe1(buf + pos, len - pos, &rec);
          assert_true(n > 0);
          if (pos == 0)
            {
              assert_int_equal(rec.which_kind,
                               PNUT_TEST_MESSAGES1_RECORD_HEAD_TAG);
              assert_int_equal(rec.kind.head.conversation, c);
              assert_int_equal(strlen(rec.kind.head.peer), 32);
              assert_memory_equal(rec.kind.head.peer, NODE, 32);
            }

          about_seen += rec.which_kind == 0;
          if (rec.which_kind == PNUT_TEST_MESSAGES1_RECORD_MESSAGE_TAG)
            {
              messages++;
              if (rec.kind.message.id == longest)
                {
                  assert_string_equal(rec.kind.message.text, text);
                  assert_int_equal(strlen(rec.kind.message.sender), 31);
                }
            }
        }
    }

  assert_int_equal(messages, 3);
  assert_int_equal(about_seen, 1);

  /* Here, all of it, but the longest one's hops and signal */

  st_reload(s);
  assert_int_equal(s->store.cut, 0);
  st_page(s, c, 0, &page);
  assert_string_equal(page.messages[0].text, text);
  assert_string_equal(page.messages[0].sender, sender);
  assert_false(page.messages[0].has_hops);
  assert_string_equal(page.messages[1].sender, NODE);
  assert_true(page.messages[1].has_hops);
  assert_int_equal(page.messages[1].hops, 2);
  assert_int_equal(page.messages[1].rssi_dbm, -97);
  assert_int_equal(page.messages[1].snr_cdb, -650);

  /* The first segment rewritten there, then the phone brought forward */

  st_rewrite1(s, c, 1);
  st_reload(s);
  conv = store_find_peer(&s->store, MESH, NODE);
  assert_non_null(conv);
  assert_int_equal(conv->id, c);
  assert_int_equal(conv->count, 3);
  assert_true(conv->about.group);
  assert_string_equal(conv->about.title, "#example, renamed");
  st_page(s, c, page.messages[0].id, &page);
  assert_int_equal(strlen(page.messages[0].sender), 32);
  assert_false(page.messages[0].has_hops);
  st_free(s);

  /* The only one: under the 32 bytes that firmware left of its peer */

  s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  assert_int_equal(st_deliver(s, NODE, &about, "Ada", "one", "k1"), 0);
  st_rewrite1(s, s->w.conversation, 1);
  st_reload(s);
  assert_null(store_find_peer(&s->store, MESH, NODE));
  assert_int_equal(s->store.nconvs, 1);
  assert_int_equal(s->store.convs[0].count, 1);
  assert_false(s->store.convs[0].about.group);
  st_free(s);
}

/****************************************************************************
 * Name: test_store_about
 *
 * Description:
 *   What a conversation is, kept as it changes: with a message, and by
 *   itself; an empty title leaves the one it has; the same after a
 *   restart, in later segments, and once the segment that said it last is
 *   rewritten without a message; the caller's own conversations alone.
 *
 ****************************************************************************/

static bool st_only_mesh(FAR const char *transport, FAR void *arg)
{
  return strcmp(transport, MESH) == 0;
}

static void test_store_about(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, 500);
  struct store_rewrite_s rw;
  pnut_messages_conversations_t convs;
  pnut_messages_about_t about;
  FAR struct store_conv_s *conv;
  uint64_t c;
  uint32_t last;
  int i;

  memset(&about, 0, sizeof(about));
  about.group = true;
  strcpy(about.title, "#one");
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "hi", "k0"), 0);
  c = s->w.conversation;
  assert_int_equal(store_plan_about(&s->store, c, &about, &s->w),
                   -EALREADY);
  assert_int_equal(store_plan_about(&s->store, 99, &about, &s->w),
                   -ENOENT);

  about.title[0] = '\0';
  about.public   = true;
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "again", "k1"), 0);
  assert_string_equal(store_find(&s->store, c)->about.title, "#one");
  assert_true(store_find(&s->store, c)->about.public);
  assert_int_equal(st_message(s, "sms", "+1", "an SMS", false, "k"), 0);

  store_conversations(&s->store, 0, st_only_mesh, NULL, &convs);
  assert_int_equal(convs.conversations_count, 1);
  assert_false(convs.more);
  assert_int_equal(convs.conversations[0].id, c);
  assert_string_equal(convs.conversations[0].title, "#one");
  assert_true(convs.conversations[0].group);
  assert_true(convs.conversations[0].public);
  assert_false(convs.conversations[0].read_only);

  /* Read and queued ones into later segments: each head says it */

  assert_int_equal(st_run(s, store_plan_read(&s->store, c, 0, &s->w)), 0);
  for (i = 0; i < 8; i++)
    {
      assert_int_equal(st_message(s, MESH, "ch-1", "queued, and stays in "
                                  "its segment when room is made", true,
                                  NULL), 0);
    }

  /* The newest thing said, in the last segment, with one that may go */

  while (store_find(&s->store, c)->segs[
           store_find(&s->store, c)->nsegs - 1].size < 380)
    {
      assert_int_equal(st_message(s, MESH, "ch-1", "queued", true, NULL),
                       0);
    }

  assert_int_equal(st_message(s, MESH, "ch-1", "This one starts the last "
                              "segment, and will be deleted from it, which "
                              "leaves nothing there but what was said",
                              true, NULL), 0);
  assert_true(s->w.create);
  about = store_find(&s->store, c)->about;
  strcpy(about.title, "#two");
  about.closed = true;
  i = (int)s->w.message;
  assert_int_equal(st_run(s, store_plan_about(&s->store, c, &about,
                                              &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, i, &s->w)),
                   0);
  conv = store_find(&s->store, c);
  last = conv->segs[conv->nsegs - 1].number;
  assert_int_equal(s->w.segment, last);

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_string_equal(conv->about.title, "#two");
  assert_true(conv->about.closed);
  assert_ptr_equal(store_closed(&s->store, MESH, true), conv);
  assert_null(store_closed(&s->store, MESH, false));

  /* Room made: the last segment has nothing but its head left */

  s->store.limit = 1;
  for (i = 0; store_plan_room(&s->store, &rw) == 0; i++)
    {
      assert_true(i < 50);
      store_rewrite_run(&rw);
      assert_int_equal(rw.ret, 0);
      store_rewritten(&s->store, &rw);
    }

  conv = store_find(&s->store, c);
  assert_int_equal(conv->segs[conv->nsegs - 1].number, last);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_non_null(conv);
  assert_string_equal(conv->about.title, "#two");
  assert_true(conv->about.closed);
  assert_true(conv->about.group);

  st_free(s);
}

/****************************************************************************
 * Name: test_store_about_public
 *
 * Description:
 *   A delivery without a title says little of its conversation: that anyone
 *   may read it stays as it was said, and may be said, but not taken back.
 *   With a title it may.
 *
 ****************************************************************************/

static void test_store_about_public(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  pnut_messages_about_t about;
  uint64_t c;

  memset(&about, 0, sizeof(about));
  about.group  = true;
  about.public = true;
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "one", "k1"), 0);
  c = s->w.conversation;
  assert_true(store_find(&s->store, c)->about.public);
  about.public = false;
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "two", "k2"), 0);
  assert_true(store_find(&s->store, c)->about.public);
  st_reload(s);
  assert_true(store_find(&s->store, c)->about.public);

  strcpy(about.title, "Example");
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "three", "k3"), 0);
  assert_false(store_find(&s->store, c)->about.public);
  st_free(s);
}

/****************************************************************************
 * Name: test_store_about_kept
 *
 * Description:
 *   A segment rewritten with none of its messages left: it stays, its head
 *   alone, only while it is the last to say what the conversation is, be
 *   it by its head; another that said it before goes.
 *
 ****************************************************************************/

static void test_store_about_kept(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, 600);
  pnut_messages_about_t about;
  FAR struct store_conv_s *conv;
  uint64_t c;
  char key[16];
  int i;

  /* The first segment: the name changed by a record of its own */

  memset(&about, 0, sizeof(about));
  about.group = true;
  strcpy(about.title, "#one");
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "hi", "k0"), 0);
  c = s->w.conversation;
  strcpy(about.title, "#two");
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "hi", "k1"), 0);
  assert_int_equal(s->w.segment, 1);

  /* On into the third, whose head says a new name */

  for (i = 2; s->w.segment < 3; i++)
    {
      assert_true(i < 50);
      snprintf(key, sizeof(key), "k%d", i);
      conv = store_find(&s->store, c);
      if (conv->nsegs == 2 && conv->segs[1].size > 520)
        {
          strcpy(about.title, "#three");
        }

      assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "a message in "
                                  "a channel", key), 0);
    }

  assert_true(s->w.create);
  assert_string_equal(store_find(&s->store, c)->about.title, "#three");
  assert_int_equal(store_find(&s->store, c)->nsegs, 3);

  /* Its only message deleted, by a record in it */

  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, s->w.message,
                                               &s->w)), 0);
  assert_int_equal(s->w.segment, 3);
  st_compact(s, c, 3);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_string_equal(conv->about.title, "#three");
  assert_int_equal(conv->nsegs, 3);

  /* The first's deleted: nothing in it is of use any more */

  for (i = 0; i < (int)conv->nmsgs; i++)
    {
      if (conv->msgs[i].segment == 1)
        {
          conv->msgs[i].flags |= STORE_DELETED;
        }
    }

  st_compact(s, c, 1);
  assert_int_equal(store_find(&s->store, c)->nsegs, 2);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->nsegs, 2);
  assert_string_equal(conv->about.title, "#three");

  /* One of which nothing was said, until a record in its second */

  do
    {
      assert_int_equal(st_message(s, MESH, "a node", "a message to a node",
                                  true, NULL), 0);
    }
  while (s->w.segment < 2);

  c = s->w.conversation;
  assert_true(s->w.create);
  about.group = false;
  strcpy(about.title, "Ada's node");
  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, s->w.message,
                                               &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_about(&s->store, c, &about,
                                              &s->w)), 0);
  assert_int_equal(s->w.segment, 2);
  st_compact(s, c, 2);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_string_equal(conv->about.title, "Ada's node");
  st_free(s);
}

/****************************************************************************
 * Name: test_store_group
 *
 * Description:
 *   A group conversation keeps its newest 300 messages: past them its
 *   oldest go, read or not, queued too, said on flash in the same write:
 *   none comes back at a restart, though others were deleted since; a key
 *   gone so is still known; the room comes back by compaction.  A
 *   conversation with a peer is not cut so.
 *
 ****************************************************************************/

static void test_store_group(void **state)
{
  FAR struct st_s *s = st_new(1024 * 1024, STORE_SEGMENT_MAX);
  struct store_rewrite_s rw;
  pnut_messages_about_t about;
  FAR struct store_conv_s *conv;
  uint64_t first;
  uint64_t c;
  off_t size;
  char key[16];
  int i;

  memset(&about, 0, sizeof(about));
  about.group = true;
  strcpy(about.title, "#busy");
  for (i = 0; i < STORE_GROUP_MAX; i++)
    {
      snprintf(key, sizeof(key), "k%d", i);
      assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "a message in "
                                  "a busy channel", key), 0);
    }

  c     = s->w.conversation;
  first = s->w.message - STORE_GROUP_MAX + 1;
  conv  = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_false(s->store.dropped);

  size = st_size(s->w.path);
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "a message in a "
                              "busy channel", "one more"), 0);
  assert_true(s->store.dropped);
  assert_int_equal(st_size(s->w.path) - size, s->w.len);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_int_equal(conv->unread, STORE_GROUP_MAX);
  assert_true(store_msg(conv, first)->flags & STORE_DELETED);
  assert_false(store_msg(conv, first + 1)->flags & STORE_DELETED);
  assert_int_equal(store_plan_status(&s->store, first,
                   PNUT_MESSAGES_MESSAGE_STATUS_READ, 0, "", &s->w),
                   -ENOENT);
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "again", "k0"),
                   -EEXIST);

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_int_equal(conv->unread, STORE_GROUP_MAX);
  assert_true(store_msg(conv, first)->flags & STORE_DELETED);

  /* Two deleted, then a restart: the ones that went stay gone */

  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, first + 200,
                                               &s->w)), 0);
  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, first + 201,
                                               &s->w)), 0);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX - 2);
  assert_int_equal(conv->unread, STORE_GROUP_MAX - 2);
  assert_true(store_msg(conv, first)->flags & STORE_DELETED);
  assert_false(store_msg(conv, first + 1)->flags & STORE_DELETED);

  /* Room for two again: none goes for them */

  s->store.dropped = false;
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "again", "m1"), 0);
  assert_int_equal(st_deliver(s, "ch-1", &about, "Ada", "again", "m2"), 0);
  assert_false(s->store.dropped);
  assert_int_equal(store_find(&s->store, c)->count, STORE_GROUP_MAX);

  /* Mostly messages that went: rewritten without them */

  for (i = 0; i < STORE_GROUP_MAX + 10; i++)
    {
      assert_int_equal(st_message(s, MESH, "ch-1", "a message in a busy "
                                  "channel", true, NULL), 0);
    }

  size = st_size(s->w.path);
  assert_int_equal(store_plan_compact(&s->store, &rw), 0);
  store_rewrite_run(&rw);
  assert_int_equal(rw.ret, 0);
  store_rewritten(&s->store, &rw);
  assert_true(st_size(s->w.path) < size / 2 + STORE_FRAME_MAX);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_int_equal(conv->nmsgs, STORE_GROUP_MAX);
  assert_int_equal(conv->unread, 0);
  assert_string_equal(conv->about.title, "#busy");

  for (i = 0; i < STORE_GROUP_MAX + 5; i++)
    {
      assert_int_equal(st_message(s, "sms", "+1", "an SMS", false, NULL),
                       0);
    }

  assert_int_equal(store_find(&s->store, s->w.conversation)->count,
                   STORE_GROUP_MAX + 5);
  st_free(s);
}

/****************************************************************************
 * Name: test_store_group_late
 *
 * Description:
 *   A conversation said to be a group once it has more than a group keeps:
 *   all those past it go at once, in that write, and stay gone, read by the
 *   firmware from before it as one deleted; also once the segment with the
 *   last of them, then the one that says so, are rewritten.
 *
 ****************************************************************************/

static void test_store_group_late(void **state)
{
  FAR struct st_s *s = st_new(1024 * 1024, 2000);
  pnut_messages_about_t about;
  pnut_test_messages1_record_t rec;
  static uint8_t buf[32 * 1024];
  char path[STORE_PATH_MAX];
  FAR struct store_conv_s *conv;
  uint64_t first;
  uint64_t last;
  uint64_t c;
  uint64_t deleted = 0;
  uint32_t says;
  uint32_t with;
  size_t len;
  size_t pos;
  int n;
  int i;

  for (i = 0; i < STORE_GROUP_MAX + 40; i++)
    {
      assert_int_equal(st_message(s, MESH, "ch-1", "before it is known to "
                                  "be a channel's", false, NULL), 0);
    }

  c     = s->w.conversation;
  first = s->w.message - STORE_GROUP_MAX - 40 + 1;
  last  = first + 40 - 1;
  memset(&about, 0, sizeof(about));
  about.group = true;
  assert_int_equal(st_run(s, store_plan_about(&s->store, c, &about,
                                              &s->w)), 0);
  says = s->w.segment;
  conv = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_int_equal(conv->unread, STORE_GROUP_MAX);
  with = store_msg(conv, last)->segment;
  assert_true(store_msg(conv, first)->segment < with && with < says);

  len = st_file(s, c, says, buf, sizeof(buf), path);
  for (pos = 0; pos < len; pos += (size_t)n)
    {
      n = st_unframe1(buf + pos, len - pos, &rec);
      assert_true(n > 0);
      if (rec.which_kind == PNUT_TEST_MESSAGES1_RECORD_DELETED_TAG)
        {
          deleted = rec.kind.deleted.id;
        }
    }

  assert_int_equal(deleted, last);

  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_true(store_msg(conv, first)->flags & STORE_DELETED);

  st_compact(s, c, with);
  assert_null(store_msg(store_find(&s->store, c), last));
  assert_non_null(store_msg(store_find(&s->store, c), first));
  st_compact(s, c, says);
  st_reload(s);
  conv = store_find(&s->store, c);
  assert_int_equal(s->store.cut, 0);
  assert_int_equal(conv->count, STORE_GROUP_MAX);
  assert_int_equal(conv->unread, STORE_GROUP_MAX);
  assert_true(store_msg(conv, first)->flags & STORE_DELETED);
  assert_false(store_msg(conv, last + 1)->flags & STORE_DELETED);

  /* One with more than a group keeps, as the firmware before leaves it:
   * one deleted takes no other with it, and the next message brings it
   * down
   */

  conv->about.group = false;
  for (i = 0; i < 5; i++)
    {
      assert_int_equal(st_message(s, MESH, "ch-1", "one more", true, NULL),
                       0);
    }

  store_find(&s->store, c)->about.group = true;
  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, s->w.message,
                                               &s->w)), 0);
  assert_int_equal(store_find(&s->store, c)->count, STORE_GROUP_MAX + 4);
  assert_int_equal(st_message(s, MESH, "ch-1", "one more", true, NULL), 0);
  assert_int_equal(store_find(&s->store, c)->count, STORE_GROUP_MAX);
  st_free(s);
}

/****************************************************************************
 * Name: test_store_receipts
 *
 * Description:
 *   How a message was delivered, kept with its status, changed by a later
 *   one, and folded into its record as its segment is rewritten; none once
 *   it is queued again.
 *
 ****************************************************************************/

static void test_store_receipts(void **state)
{
  FAR struct st_s *s = st_new(S_LIMIT, STORE_SEGMENT_MAX);
  struct store_rewrite_s rw;
  pnut_messages_page_t page;
  uint64_t c;
  uint64_t a;
  uint64_t b;

  assert_int_equal(st_message(s, MESH, "node", "to a node", true, NULL), 0);
  c = s->w.conversation;
  a = s->w.message;
  assert_int_equal(st_message(s, MESH, "node", "again", true, NULL), 0);
  b = s->w.message;
  assert_int_equal(st_run(s, store_plan_status(&s->store, a, DELIVERED,
                                               ACKNOWLEDGED, "", &s->w)),
                   0);
  assert_int_equal(st_run(s, store_plan_status(&s->store, b, DELIVERED,
                                               REPEATED, "", &s->w)), 0);
  assert_int_equal(store_plan_status(&s->store, b, DELIVERED, REPEATED, "",
                                     &s->w), -EALREADY);
  st_page(s, c, 0, &page);
  assert_int_equal(page.messages[0].receipt, REPEATED);
  assert_int_equal(page.messages[1].receipt, ACKNOWLEDGED);
  assert_int_equal(st_run(s, store_plan_status(&s->store, b, DELIVERED,
                                               ACKNOWLEDGED, "", &s->w)),
                   0);

  st_reload(s);
  st_page(s, c, 0, &page);
  assert_int_equal(page.messages[0].receipt, ACKNOWLEDGED);

  /* Rewritten: a third deleted, most of the segment */

  assert_int_equal(st_message(s, MESH, "node", "a third, longer than the "
                              "other two are together, by far", true, NULL),
                   0);
  assert_int_equal(st_run(s, store_plan_delete(&s->store, c, s->w.message,
                                               &s->w)), 0);
  store_find(&s->store, c)->segs[0].size += STORE_COMPACT_MIN;
  store_find(&s->store, c)->segs[0].dead += STORE_COMPACT_MIN;
  assert_int_equal(store_plan_compact(&s->store, &rw), 0);
  store_rewrite_run(&rw);
  assert_int_equal(rw.ret, 0);
  store_rewritten(&s->store, &rw);
  st_reload(s);
  st_page(s, c, 0, &page);
  assert_int_equal(page.messages_count, 2);
  assert_int_equal(page.messages[0].receipt, ACKNOWLEDGED);
  assert_int_equal(page.messages[1].receipt, ACKNOWLEDGED);
  assert_int_equal(page.messages[1].status, DELIVERED);

  assert_int_equal(st_run(s, store_plan_status(&s->store, a,
                   PNUT_MESSAGES_MESSAGE_STATUS_QUEUED, 0, "", &s->w)), 0);
  st_page(s, c, 0, &page);
  assert_int_equal(page.messages[1].receipt, 0);

  st_free(s);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_store_frame),
    cmocka_unit_test(test_store_messages),
    cmocka_unit_test(test_store_statuses),
    cmocka_unit_test(test_store_cut),
    cmocka_unit_test(test_store_segments),
    cmocka_unit_test(test_store_room),
    cmocka_unit_test(test_store_broken),
    cmocka_unit_test(test_store_records),
    cmocka_unit_test(test_store_compact),
    cmocka_unit_test(test_store_ids),
    cmocka_unit_test(test_store_aside),
    cmocka_unit_test(test_store_older),
    cmocka_unit_test(test_store_put_back),
    cmocka_unit_test(test_store_about),
    cmocka_unit_test(test_store_about_public),
    cmocka_unit_test(test_store_about_kept),
    cmocka_unit_test(test_store_group),
    cmocka_unit_test(test_store_group_late),
    cmocka_unit_test(test_store_receipts),
  };

  return cmocka_run_group_tests_name("store", tests, NULL, NULL);
}
