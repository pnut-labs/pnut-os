/****************************************************************************
 * pnut-os/tests/unit/test_msgapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Messages app (RFC 0037) against a fake system UI and a fake
 * Messages: what it shows, sends, marks and deletes for what the owner
 * does.  Made-up conversations and messages only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_UPDATES  16
#define NOW           1790078820  /* 2026-09-22 14:07 in Warsaw */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-msgapp-XXXXXX";
static FAR struct pnut_loop_s *g_loop;
static struct msgapp_s *g_app;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static int g_reason;
static pnut_ui_welcome_token_t g_token;
static pnut_ui_show_request_t g_show;     /* The last Show */
static int g_shows;
static int g_sheets;                      /* Of them, sheets */
static uint32_t g_count = 9;              /* Each conversation's messages */
static char g_detail[160];                /* The last sheet's detail */
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static pnut_ui_bubbles_request_t g_bubbles;
static int g_nbubbles;
static pnut_ui_resume_request_t g_resume;
static int g_resumes;
static int g_leaves;

/* The fake Messages: its conversations, what the app asked */

static struct pnut_messages_server_s g_msgs;
static FAR struct pnut_publisher_s *g_change;
static int g_nconvs;
static int g_unread;                      /* Each conversation's */
static pnut_messages_send_request_t g_send;
static int g_sends;
static pnut_messages_delete_request_t g_delete;
static int g_deletes;
static pnut_messages_mark_read_request_t g_mark;
static int g_marks;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The fake system UI */

static void ui_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
}

static void ui_closed(FAR struct pnut_stream_s *stream, int status,
                      FAR void *arg)
{
  g_streaming = false;
}

static void push(FAR const pnut_ui_event_t *ev)
{
  assert_true(g_streaming);
  assert_int_equal(pnut_ui_open_push(&g_ui, &g_stream, ev), 0);
}

static void ui_open(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_open_request_t *in, FAR void *arg)
{
  pnut_ui_event_t ev;

  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 2;
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  push(&ev);
}

static void ui_ok(FAR const struct pnut_request_s *req,
                  CODE int (*reply)(FAR struct pnut_ui_server_s *,
                                    FAR const struct pnut_request_s *, int,
                                    FAR const pnut_ui_reply_t *))
{
  pnut_ui_reply_t out;

  memset(&out, 0, sizeof(out));
  reply(&g_ui, req, PNUT_STATUS_OK, &out);
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  if (in->sheet)
    {
      g_sheets++;
      strlcpy(g_detail, in->content.confirm.detail, sizeof(g_detail));
    }

  g_show = *in;
  g_shows++;
  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  assert_true(g_nupdates < FAKE_UPDATES);
  g_updates[g_nupdates++] = *in;
  ui_ok(req, pnut_ui_update_reply);
}

static void ui_rows(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_rows_request_t *in, FAR void *arg)
{
  g_rows = *in;
  g_nrows++;
  ui_ok(req, pnut_ui_rows_reply);
}

static void ui_bubbles(FAR struct pnut_ui_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_ui_bubbles_request_t *in,
                       FAR void *arg)
{
  g_bubbles = *in;
  g_nbubbles++;
  ui_ok(req, pnut_ui_bubbles_reply);
}

static void ui_resume(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_resume_request_t *in, FAR void *arg)
{
  g_resume = *in;
  g_resumes++;
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open    = ui_open,
  .show    = ui_show,
  .update  = ui_update,
  .rows    = ui_rows,
  .leave   = ui_leave,
  .resume  = ui_resume,
  .bubbles = ui_bubbles
};

/* The fake Messages: conversations 1 to g_nconvs, the newest first, each
 * with nine messages, ids n * 100 + 1 to 9, the odd ones the owner's
 */

static void fake_peer(int n, FAR char *buf, size_t size)
{
  snprintf(buf, size, "+100000000%02d", n);
}

static void msgs_convs(FAR struct pnut_messages_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_messages_page_request_t *in,
                       FAR void *arg)
{
  pnut_messages_conversations_t out;
  FAR pnut_messages_conversation_t *c;
  int n = in->after == 0 ? g_nconvs : (int)in->after - 1;

  memset(&out, 0, sizeof(out));
  for (; n >= 1 && out.conversations_count < 8; n--)
    {
      c = &out.conversations[out.conversations_count++];
      c->id = n;
      strcpy(c->transport, "sms");
      fake_peer(n, c->peer, sizeof(c->peer));
      c->count = g_count;
      c->unread = g_unread;
      snprintf(c->latest, sizeof(c->latest), "Message %d", n * 100 + 9);
      c->stored = NOW - (g_nconvs - n) * 3600;
    }

  out.more = n >= 1;
  pnut_messages_conversations_reply(server, req, PNUT_STATUS_OK, &out);
}

static void msgs_read(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_read_request_t *in,
                      FAR void *arg)
{
  pnut_messages_page_t out;
  FAR pnut_messages_message_t *m;
  uint64_t base = in->conversation * 100;
  uint64_t id = in->after == 0 ? base + 9 : in->after - 1;

  memset(&out, 0, sizeof(out));
  for (; id > base && out.messages_count < 2; id--)
    {
      m = &out.messages[out.messages_count++];
      m->id = id;
      m->out = id % 2 == 1;
      snprintf(m->text, sizeof(m->text), "Message %lu", (unsigned long)id);
      m->stored = NOW - (base + 9 - id) * 60;
      m->status = m->out ? PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED :
                           PNUT_MESSAGES_MESSAGE_STATUS_READ;
    }

  out.more = id > base;
  pnut_messages_read_reply(server, req, PNUT_STATUS_OK, &out);
}

static void msgs_mark(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_mark_read_request_t *in,
                      FAR void *arg)
{
  pnut_messages_reply_t out;

  g_mark = *in;
  g_marks++;
  memset(&out, 0, sizeof(out));
  pnut_messages_mark_read_reply(server, req, PNUT_STATUS_OK, &out);
}

static void msgs_delete(FAR struct pnut_messages_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_messages_delete_request_t *in,
                        FAR void *arg)
{
  pnut_messages_reply_t out;

  g_delete = *in;
  g_deletes++;
  memset(&out, 0, sizeof(out));
  pnut_messages_delete_reply(server, req, PNUT_STATUS_OK, &out);
}

static void msgs_send(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_send_request_t *in,
                      FAR void *arg)
{
  pnut_messages_sent_t out;

  g_send = *in;
  g_sends++;
  memset(&out, 0, sizeof(out));
  out.conversation = 1;
  out.message = 999;
  pnut_messages_send_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_messages_handlers_s g_msgs_handlers =
{
  .conversations = msgs_convs,
  .read          = msgs_read,
  .mark_read     = msgs_mark,
  .delete        = msgs_delete,
  .send          = msgs_send
};

/* Events the fake system UI sends */

static void input(uint32_t screen, int action, uint32_t row,
                  uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row = row;
  ev.kind.input.option = option;
  push(&ev);
}

static void page(uint32_t screen, uint32_t first)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = screen;
  ev.kind.page.first = first;
  push(&ev);
}

static void text(FAR const char *t, bool live)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = MSGAPP_THREAD;
  strcpy(ev.kind.text.text, t);
  ev.kind.text.live = live;
  push(&ev);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *s = arg;

  if (s->run != NULL)
    {
      s->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, MSGAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  assert_int_equal(pnut_messages_serve(g_loop, MSGAPP_MESSAGES, 0,
                                       &g_msgs_handlers, NULL, &g_msgs),
                   0);
  assert_int_equal(pnut_messages_change_advertise(g_loop, &g_change), 0);

  msgapp_init(g_app);
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_topic_unadvertise(g_change);
  pnut_ui_close(&g_ui);
  pnut_messages_close(&g_msgs);
  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-msgapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_streaming = false;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  memset(&g_token, 0, sizeof(g_token));
  g_shows = g_sheets = g_nupdates = g_nrows = g_nbubbles = 0;
  g_resumes = g_leaves = g_sends = g_deletes = g_marks = 0;
  g_nconvs = 10;
  g_unread = 0;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  free(g_app);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/* The last Update of a kind, or NULL */

static FAR const pnut_ui_update_request_t *updated(int tag)
{
  int i;

  for (i = g_nupdates - 1; i >= 0; i--)
    {
      if (g_updates[i].which_change == tag)
        {
          return &g_updates[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: test_msgapp_sms
 *
 * Description:
 *   The composer's counter (Msg-Spec, M11): GSM against 160, a Polish
 *   letter makes it UTF-16 against 70; longer, the parts' 153 or 67 each;
 *   GSM's extension takes two.
 ****************************************************************************/

static void test_msgapp_sms(void **state)
{
  char buf[16];
  char long_text[200];

  msgapp_sms_count("", buf, sizeof(buf));
  assert_string_equal(buf, "0/160");
  msgapp_sms_count("Hello", buf, sizeof(buf));
  assert_string_equal(buf, "5/160");
  msgapp_sms_count("Sp\xc3\xb3\xc5\xba" "ni\xc4\x99 si\xc4\x99 10 minut, "
                   "tramwaj stoi. Zam\xc3\xb3w mi herbat\xc4\x99?", buf,
                   sizeof(buf));

  /* Msg-Editor-SMS's text, 53 characters (the board's mock-up says 54) */

  assert_string_equal(buf, "53/70");
  msgapp_sms_count("{x}", buf, sizeof(buf));
  assert_string_equal(buf, "5/160");
  msgapp_sms_count("\xe2\x82\xac", buf, sizeof(buf));
  assert_string_equal(buf, "2/160");      /* The euro sign */
  msgapp_sms_count("\xc3\xa9\xc3\xa0", buf, sizeof(buf));
  assert_string_equal(buf, "2/160");      /* GSM's own accents */

  memset(long_text, 'a', 161);
  long_text[161] = '\0';
  msgapp_sms_count(long_text, buf, sizeof(buf));
  assert_string_equal(buf, "161/306");
  memcpy(long_text, "\xc4\x85", 2);       /* One letter more than GSM */
  long_text[71] = '\0';
  msgapp_sms_count(long_text, buf, sizeof(buf));
  assert_string_equal(buf, "70/70");
  long_text[71] = 'a';
  long_text[72] = '\0';
  msgapp_sms_count(long_text, buf, sizeof(buf));
  assert_string_equal(buf, "71/134");
}

/****************************************************************************
 * Name: test_msgapp_inbox
 *
 * Description:
 *   Opened: the inbox, newest first, a row for each conversation (its
 *   number's last two digits for a lead, the newest text, its time); 30
 *   conversations: 20 shown, the rest a page the system UI asks.
 ****************************************************************************/

static void ask_rows(void)
{
  page(MSGAPP_INBOX, 20);
}

static void test_msgapp_inbox(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ask_rows },
    { 500, NULL },
  };

  g_nconvs = 30;
  g_unread = 1;
  run(steps, 2);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  assert_string_equal(g_show.title, "Messages");
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_show.content.list.count, 30);
  assert_int_equal(g_show.content.list.rows_count, 20);
  assert_string_equal(g_show.content.list.rows[0].title, "+10000000030");
  assert_string_equal(g_show.content.list.rows[0].lead, "30");
  assert_true(g_show.content.list.rows[0].initials);
  assert_string_equal(g_show.content.list.rows[0].detail, "Message 3009");
  assert_int_equal(g_show.content.list.rows[0].which_value,
                   PNUT_UI_ROW_AT_TAG);
  assert_int_equal(g_show.content.list.rows[0].value.at, NOW);
  assert_true(g_show.content.list.rows[0].unread);
  assert_int_equal(g_nrows, 1);
  assert_int_equal(g_rows.first, 20);
  assert_int_equal(g_rows.rows_count, 10);
  assert_string_equal(g_rows.rows[9].title, "+10000000001");
  assert_int_equal(g_resumes, 1);         /* Its place: the inbox */
  assert_int_equal(g_resume.token.size, 0);
}

/****************************************************************************
 * Name: test_msgapp_empty
 *
 * Description:
 *   No conversations: Empty, its primary action off.
 ****************************************************************************/

static void test_msgapp_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  g_nconvs = 0;
  run(steps, 1);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_true(g_show.middle_off);
}

/****************************************************************************
 * Name: test_msgapp_thread
 *
 * Description:
 *   A row opened: the thread, its six newest messages oldest first, the
 *   owner's with their marks, the composer counting; marked read up to the
 *   newest; an older page as asked, the last.
 ****************************************************************************/

static void open_first(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void ask_older(void)
{
  page(MSGAPP_THREAD, 6);
}

static void test_msgapp_thread(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, ask_older },
    { 700, NULL },
  };

  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;

  g_unread = 2;
  run(steps, 3);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000010");
  assert_string_equal(g_show.middle, "Send");
  assert_int_equal(g_show.which_content,
                   PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG);
  assert_int_equal(c->bubbles_count, 6);
  assert_int_equal(c->bubbles[0].id, 1004);
  assert_int_equal(c->bubbles[5].id, 1009);
  assert_string_equal(c->bubbles[5].text, "Message 1009");
  assert_true(c->bubbles[5].out);
  assert_int_equal(c->bubbles[5].mark, PNUT_UI_BUBBLE_MARK_DELIVERED);
  assert_false(c->bubbles[4].out);
  assert_int_equal(c->bubbles[4].mark, PNUT_UI_BUBBLE_MARK_NONE);
  assert_int_equal(c->bubbles[5].at, NOW);
  assert_true(c->more);
  assert_true(c->has_field);
  assert_true(c->field.live);
  assert_string_equal(c->field.via, "SMS");
  assert_string_equal(c->field.hint, "0/160");

  assert_int_equal(g_marks, 1);
  assert_int_equal(g_mark.conversation, 10);
  assert_int_equal(g_mark.upto, 1009);

  assert_int_equal(g_nbubbles, 1);
  assert_int_equal(g_bubbles.first, 6);
  assert_int_equal(g_bubbles.bubbles_count, 3);
  assert_int_equal(g_bubbles.bubbles[0].id, 1001);
  assert_int_equal(g_bubbles.bubbles[2].id, 1003);
  assert_false(g_bubbles.more);

  /* Its place: the thread, by its id, transport and peer */

  assert_int_equal(g_resume.token.size, 8 + 4 + 13);
}

/****************************************************************************
 * Name: test_msgapp_send
 *
 * Description:
 *   The composer: its echo counted into the hint; its text submitted sent
 *   by SMS to the thread's peer, then a bubble of it, the draft cleared,
 *   the hint back to nothing.
 ****************************************************************************/

static void echo(void)
{
  text("Hej", true);
}

static void submit(void)
{
  text("Hej", false);
}

static void test_msgapp_send(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, echo },
    { 600, submit },
    { 800, NULL },
  };

  FAR const pnut_ui_update_request_t *u;

  run(steps, 4);
  assert_int_equal(g_sends, 1);
  assert_string_equal(g_send.transport, "sms");
  assert_string_equal(g_send.peer, "+10000000010");
  assert_string_equal(g_send.text, "Hej");

  u = updated(PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG);
  assert_non_null(u);
  assert_int_equal(u->change.bubble.id, 999);
  assert_true(u->change.bubble.out);
  assert_int_equal(u->change.bubble.mark, PNUT_UI_BUBBLE_MARK_SENDING);
  assert_string_equal(u->change.bubble.text, "Hej");
  assert_non_null(updated(PNUT_UI_UPDATE_REQUEST_DRAFT_TAG));
  assert_string_equal(g_updates[0].change.hint, "3/160");  /* The echo */

  /* A counter: drawn with the next redraw (RFC 0037, E-paper) */

  assert_true(g_updates[0].quiet);
  assert_string_equal(updated(PNUT_UI_UPDATE_REQUEST_HINT_TAG)->change.hint,
                      "0/160");
}

/****************************************************************************
 * Name: test_msgapp_delete
 *
 * Description:
 *   Deleting asks first: a Confirm sheet; cancelled, nothing is deleted;
 *   confirmed, the conversation is, and the inbox read again.  In a
 *   thread, a message, taken off the screen.
 ****************************************************************************/

static void delete_second(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 2,
        MSGAPP_OPT_DELETE);
}

static void cancel(void)
{
  input(MSGAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static void confirm(void)
{
  input(MSGAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static int g_deletes_cancelled;
static int g_shows_before;

static void keep_counts(void)
{
  g_deletes_cancelled = g_deletes;
  g_shows_before = g_shows;
}

static void test_msgapp_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, delete_second },
    { 400, cancel },
    { 450, delete_second },
    { 500, keep_counts },
    { 550, confirm },
    { 800, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_sheets, 2);
  assert_string_equal(g_detail,
                      "All 9 messages are removed from this phone.");
  assert_int_equal(g_deletes_cancelled, 0);
  assert_int_equal(g_deletes, 1);
  assert_int_equal(g_delete.conversation, 9);
  assert_int_equal(g_delete.message, 0);
  assert_true(g_shows > g_shows_before);  /* The inbox again */
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
}

/* One message: its own words (a plural, #88) */

static void test_msgapp_delete_one(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, delete_second },
    { 400, NULL },
  };

  g_count = 1;
  run(steps, 2);
  g_count = 9;
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_detail, "1 message is removed from this phone.");
}

static void remove_message(void)
{
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1008,
        MSGAPP_OPT_REMOVE);
}

static void test_msgapp_remove(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, remove_message },
    { 600, confirm },
    { 800, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_deletes, 1);
  assert_int_equal(g_delete.conversation, 10);
  assert_int_equal(g_delete.message, 1008);
  assert_non_null(updated(PNUT_UI_UPDATE_REQUEST_REMOVED_TAG));
  assert_int_equal(updated(PNUT_UI_UPDATE_REQUEST_REMOVED_TAG)->
                   change.removed, 1008);
}

/****************************************************************************
 * Name: test_msgapp_back
 *
 * Description:
 *   Back in a thread: the inbox, focused on that conversation; Back in the
 *   inbox: the app leaves.
 ****************************************************************************/

static void back_thread(void)
{
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void back_inbox(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static uint32_t g_focus;

static void keep_focus(void)
{
  g_focus = g_show.focus;
}

static void open_third(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void test_msgapp_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_third },
    { 500, back_thread },
    { 700, keep_focus },
    { 800, back_inbox },
    { 1500, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_focus, 3);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_msgapp_resumed
 *
 * Description:
 *   Started again after it was stopped behind: the thread it was in, at
 *   once.  Told to stop there: its place kept, then it leaves.
 ****************************************************************************/

static void stop(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_STOP_TAG;
  push(&ev);
}

static void test_msgapp_resumed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, stop },
    { 1500, NULL },
  };

  uint64_t id = 4;

  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  memcpy(g_token.bytes, &id, 8);
  memcpy(g_token.bytes + 8, "sms\0+10000000004", 17);
  g_token.size = 8 + 17;
  run(steps, 2);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000004");
  assert_int_equal(g_show.content.conversation.bubbles[5].id, 409);
  assert_int_equal(g_resume.token.size, 8 + 17);
  assert_memory_equal(g_resume.token.bytes, g_token.bytes, 8 + 17);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_msgapp_changed
 *
 * Description:
 *   A change to the thread open: its newest read again, each bubble
 *   updated, the newest last.
 ****************************************************************************/

static void changed(void)
{
  pnut_messages_change_t m;

  memset(&m, 0, sizeof(m));
  m.conversation = 10;
  m.seq = 1;
  assert_int_equal(pnut_messages_change_publish(g_change, &m), 0);
}

static int g_updates_before;

static void keep_updates(void)
{
  g_updates_before = g_nupdates;
}

static void test_msgapp_changed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 450, keep_updates },
    { 500, changed },
    { 800, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_nupdates - g_updates_before, 6);
  assert_int_equal(g_updates[g_nupdates - 1].which_change,
                   PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG);
  assert_int_equal(g_updates[g_nupdates - 1].change.bubble.id, 1009);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_msgapp_sms),
    cmocka_unit_test_setup_teardown(test_msgapp_inbox, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_thread, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_send, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_delete_one, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_remove, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_back, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_resumed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_changed, setup, teardown),
  };

  return cmocka_run_group_tests_name("msgapp", tests, NULL, NULL);
}
