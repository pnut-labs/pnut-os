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

/* A channel's title and a sender's name, made up, with a letter of two
 * bytes across the end of what the system UI takes of each
 */

#define TITLE   "#a channel with a rather long title of 47 bytes\xc4\x85 more"
#define SENDER  "0123456789abcdef0123456789abcde\xc4\x85" "0123456789"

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
static char g_action[33];                 /* NOTIFIED's */
static uint64_t g_action_conv;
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

/* The Editor's text written down after its Show (Text) */

static char g_down[1531];
static size_t g_down_len;
static uint32_t g_down_size;
static int g_editors;                     /* Editors shown */

/* The Editor's Text answered at a step (true: the next one held) */

static bool g_hold_text;
static bool g_text_held;
static struct pnut_request_s g_text_req;

/* The fake Messages: its conversations, what the app asked */

static struct pnut_messages_server_s g_msgs;
static FAR struct pnut_publisher_s *g_change;
static int g_nconvs;
static int g_convs_fail;                  /* Conversations refused, times */
static uint64_t g_read_fail;              /* A conversation not read */
static int g_unread;                      /* Each conversation's */
static pnut_messages_send_request_t g_send;
static int g_sends;

/* The events the fake system UI sends are from the developer shell's keys
 * (by_hand false), not a person's
 */

static bool g_injected;
static int g_send_status;                 /* The next Send's answer */
static int g_send_code;                   /* ... and its code, refused */
static int g_sent_as;                     /* The message's status in it */

/* The conversations a mesh's, channels of a transport that counts bytes,
 * not SMS's: with a title, the senders' names, or only to be read, the
 * transport removed; and how often the transports were asked
 */

static bool g_mesh;
static bool g_read_only;
static int g_ways_asked;
static bool g_hold_send;                  /* ... held until a step */
static struct pnut_request_s g_send_held;
static pnut_messages_delete_request_t g_delete;
static int g_deletes;
static pnut_messages_mark_read_request_t g_mark;
static int g_marks;
static pnut_messages_mark_read_request_t g_marked[8];   /* Each, in order */

/* Reads held: the next ones asked, answered as a step lets them go */

static int g_hold_reads;
static struct pnut_request_s g_held[4];
static pnut_messages_read_request_t g_held_in[4];
static int g_nheld;

/* Each read's after, in the order asked */

static uint64_t g_afters[64];
static int g_nreads;

/* A message arrived: each conversation's tenth, the owner's to read */

static bool g_arrived;

/* Each message's text long: 150 letters of two bytes each */

static bool g_long;

/* One message's text longer than a bubble holds (0: none) */

static uint64_t g_longer;

/* Each conversation's messages before one arrived (nine, or up to 98); a
 * message deleted, no longer read (0: none)
 */

static int g_length;
static uint64_t g_gone;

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
  if (g_reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
    {
      strcpy(ev.kind.welcome.action, g_action);
      memcpy(ev.kind.welcome.action_data.bytes, &g_action_conv, 8);
      ev.kind.welcome.action_data.size = 8;
      ev.kind.welcome.notification = 77;
    }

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

  if (in->which_content == PNUT_UI_SHOW_REQUEST_EDITOR_TAG)
    {
      g_editors++;
      g_down_len  = 0;
      g_down_size = in->content.editor.size;
      g_down[0]   = '\0';
    }

  g_show = *in;
  g_shows++;
  ui_ok(req, pnut_ui_show_reply);
}

/* A chunk of the Editor's text written down: in order, up to its size */

static void ui_text(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_text_request_t *in, FAR void *arg)
{
  assert_int_equal(in->screen, g_show.screen);
  assert_int_equal(in->offset, g_down_len);
  assert_true(g_down_len + in->text.size <= g_down_size);
  memcpy(g_down + g_down_len, in->text.bytes, in->text.size);
  g_down_len += in->text.size;
  g_down[g_down_len] = '\0';
  if (g_hold_text)
    {
      g_hold_text = false;
      g_text_held = true;
      g_text_req  = *req;
      return;
    }

  ui_ok(req, pnut_ui_text_reply);
}

/* The Text held answered */

static void release_text(void)
{
  assert_true(g_text_held);
  g_text_held = false;
  ui_ok(&g_text_req, pnut_ui_text_reply);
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
  .bubbles = ui_bubbles,
  .text    = ui_text
};

/* The fake Messages: conversations 1 to g_nconvs, the newest first, each
 * with nine messages (g_length), ids n * 100 + 1 to 9, the odd ones the
 * owner's; one more once a message arrived, n * 100 + 10, unread; g_gone
 * left out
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

  if (g_convs_fail > 0)
    {
      g_convs_fail--;
      pnut_messages_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                         PNUT_MESSAGES_ERROR_CODE_NONE, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  for (; n >= 1 && out.conversations_count < 8; n--)
    {
      c = &out.conversations[out.conversations_count++];
      c->id = n;
      strcpy(c->transport, g_mesh ? "org.example.mesh" : "sms");
      fake_peer(n, c->peer, sizeof(c->peer));
      if (g_mesh)
        {
          strcpy(c->title, TITLE);
          c->group = true;
        }

      c->read_only = g_read_only;
      c->count = g_count;
      c->unread = g_unread;
      snprintf(c->latest, sizeof(c->latest), "Message %d", n * 100 + 9);
      c->stored = NOW - (g_nconvs - n) * 3600;
    }

  out.more = n >= 1;
  pnut_messages_conversations_reply(server, req, PNUT_STATUS_OK, &out);
}

/* The longer message's text: 700 bytes, its id first */

static void longer(uint64_t id, FAR char *text)
{
  int n = snprintf(text, 32, "Message %lu:", (unsigned long)id);

  while (n < 700)
    {
      n += snprintf(text + n, 701 - n, " on the mesh");
    }

  text[700] = '\0';
}

static void msgs_page(FAR const pnut_messages_read_request_t *in,
                      FAR pnut_messages_page_t *out)
{
  FAR pnut_messages_message_t *m;
  uint64_t base = in->conversation * 100;
  uint64_t id = in->after == 0 ? base + g_length + (g_arrived ? 1 : 0) :
                in->after - 1;

  memset(out, 0, sizeof(*out));
  for (; id > base && out->messages_count < 2; id--)
    {
      if (id == g_gone)
        {
          continue;
        }

      m = &out->messages[out->messages_count++];
      m->id = id;
      m->out = id % 2 == 1;
      snprintf(m->text, sizeof(m->text), "Message %lu", (unsigned long)id);
      if (g_long)
        {
          int i;

          for (i = 0; i < 150; i++)
            {
              memcpy(m->text + 2 * i, "\xc5\xbc", 2);
            }

          m->text[300] = '\0';
        }

      if (id == g_longer)
        {
          longer(id, m->text);
        }

      if (g_mesh && !m->out)
        {
          strcpy(m->sender, SENDER);
        }

      m->stored = NOW - (base + g_length - id) * 60;
      m->status = m->out ? PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED :
                  id == base + g_length + 1 ?
                  PNUT_MESSAGES_MESSAGE_STATUS_UNREAD :
                  PNUT_MESSAGES_MESSAGE_STATUS_READ;
    }

  out->more = id > base + (g_gone == base + 1);
}

static void msgs_read(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_read_request_t *in,
                      FAR void *arg)
{
  pnut_messages_page_t out;

  if (g_nreads < 64)
    {
      g_afters[g_nreads++] = in->after;
    }

  if (in->conversation == g_read_fail)
    {
      pnut_messages_fail(server, req, PNUT_STATUS_NOTFOUND,
                         PNUT_MESSAGES_ERROR_CODE_NONE, NULL);
      return;
    }

  if (g_hold_reads > 0)
    {
      assert_true(g_nheld < 4);
      g_hold_reads--;
      g_held[g_nheld]    = *req;
      g_held_in[g_nheld] = *in;
      g_nheld++;
      return;
    }

  msgs_page(in, &out);
  pnut_messages_read_reply(server, req, PNUT_STATUS_OK, &out);
}

/* The reads held answered, in the order asked; the next at once */

static void release_reads(void)
{
  pnut_messages_page_t out;
  int i;

  g_hold_reads = 0;
  for (i = 0; i < g_nheld; i++)
    {
      msgs_page(&g_held_in[i], &out);
      pnut_messages_read_reply(&g_msgs, &g_held[i], PNUT_STATUS_OK, &out);
    }

  g_nheld = 0;
}

static void msgs_mark(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_mark_read_request_t *in,
                      FAR void *arg)
{
  pnut_messages_reply_t out;

  g_mark = *in;
  if (g_marks < 8)
    {
      g_marked[g_marks] = *in;
    }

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
  if (in->message != 0)
    {
      g_gone = in->message;
    }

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
  if (g_hold_send)
    {
      g_hold_send = false;
      g_send_held = *req;
      return;
    }

  if (g_send_status != PNUT_STATUS_OK)
    {
      pnut_messages_fail(server, req, g_send_status, g_send_code, NULL);
      g_send_status = PNUT_STATUS_OK;
      g_send_code = PNUT_MESSAGES_ERROR_CODE_NONE;
      return;
    }

  memset(&out, 0, sizeof(out));
  out.conversation = 1;
  out.message = 999;
  out.status = g_sent_as;
  pnut_messages_send_reply(server, req, PNUT_STATUS_OK, &out);
}

/* SMS, as Telephony describes it; a mesh with 150 bytes on a channel */

static void msgs_ways(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_transports_request_t *in,
                      FAR void *arg)
{
  pnut_messages_transports_t out;

  g_ways_asked++;
  memset(&out, 0, sizeof(out));
  out.transports_count = 2;
  strcpy(out.transports[0].name, "sms");
  strcpy(out.transports[0].label, "SMS");
  strcpy(out.transports[0].icon, "messages");
  out.transports[0].has_direct  = true;
  out.transports[0].direct.max  = 255;
  out.transports[0].direct.unit = PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS;
  strcpy(out.transports[1].name, "org.example.mesh");
  strcpy(out.transports[1].label, "Example mesh, long");
  strcpy(out.transports[1].icon, "lora");
  out.transports[1].has_direct  = true;
  out.transports[1].direct.max  = 160;
  out.transports[1].has_group   = true;
  out.transports[1].group.max   = 150;
  pnut_messages_transports_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_messages_handlers_s g_msgs_handlers =
{
  .conversations = msgs_convs,
  .read          = msgs_read,
  .mark_read     = msgs_mark,
  .delete        = msgs_delete,
  .send          = msgs_send,
  .transports    = msgs_ways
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
  ev.kind.input.by_hand = !g_injected;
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
  ev.kind.text.by_hand = !g_injected;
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
  g_action[0] = '\0';
  g_action_conv = 0;
  g_shows = g_sheets = g_nupdates = g_nrows = g_nbubbles = 0;
  g_resumes = g_leaves = g_sends = g_deletes = g_marks = 0;
  g_injected = false;
  g_send_status = PNUT_STATUS_OK;
  g_send_code = PNUT_MESSAGES_ERROR_CODE_NONE;
  g_sent_as = PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
  g_mesh = g_read_only = false;
  g_ways_asked = 0;
  g_hold_send = false;
  g_nconvs = 10;
  g_convs_fail = 0;
  g_read_fail = 0;
  g_unread = 0;
  g_hold_reads = 0;
  g_nheld = 0;
  g_arrived = false;
  g_long = false;
  g_longer = 0;
  g_down_len = g_down_size = 0;
  g_editors = 0;
  g_hold_text = g_text_held = false;
  g_nreads = 0;
  g_length = 9;
  g_gone = 0;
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
 * Name: test_msgapp_unread
 *
 * Description:
 *   The conversations cannot be read (Messages refuses, or does not
 *   answer in time while it reads its files at start): not "No
 *   messages", as if there were none, but that they could not be read,
 *   shown once, and read again shortly until they are.  A thread to
 *   resume that cannot be read (its conversation gone meanwhile): the
 *   inbox, read.
 ****************************************************************************/

static char g_heading[49];

static void keep_heading(void)
{
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  strlcpy(g_heading, g_show.content.empty.heading, sizeof(g_heading));
}

static void test_msgapp_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep_heading },
    { 5000, NULL },
  };

  g_convs_fail = 2;                       /* Read on the third try */
  run(steps, 2);
  assert_string_equal(g_heading, "Couldn\xe2\x80\x99t read messages");
  assert_int_equal(g_shows, 2);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_show.content.list.count, 10);
}

static void test_msgapp_resumed_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 500, NULL },
  };

  uint64_t id = 4;

  g_read_fail = 4;
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  memcpy(g_token.bytes, &id, 8);
  memcpy(g_token.bytes + 8, "sms\0+10000000004", 17);
  g_token.size = 8 + 17;
  run(steps, 1);
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_show.content.list.count, 10);
}

/****************************************************************************
 * Name: test_msgapp_thread
 *
 * Description:
 *   A row opened: the thread, its six newest messages oldest first, the
 *   owner's with their marks, the composer counting; marked read up to the
 *   newest; an older page as asked, the last.
 ****************************************************************************/

/* An inbox row by its place, the newest first: its id, its conversation's
 * (the fake's conversations are listed g_nconvs down to 1)
 */

static uint32_t row_at(int n)
{
  return g_nconvs - n;
}

static void open_first(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(0), 0);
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

/* A thread opened with nothing unread: marked read all the same, up to
 * its newest shown, which tells Messages it was opened (a "Couldn't send"
 * goes, D10)
 */

static void test_msgapp_opened_marks(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 600, NULL },
  };

  g_unread = 0;
  run(steps, 2);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(g_marks, 1);
  assert_int_equal(g_mark.conversation, 10);
  assert_int_equal(g_mark.upto, 1009);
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
 * Name: test_msgapp_mesh
 *
 * Description:
 *   A channel's thread: named by its title in the inbox and at its top, the
 *   composer by its transport's label and icon, and counting bytes to its
 *   limit; the senders' names cut at a whole character.  A message that
 *   fails at once, its transport quiet, is marked so.  The transports only
 *   changed: asked again, and nothing drawn or read for it.
 ****************************************************************************/

static int g_mesh_shows;
static int g_mesh_reads;
static pnut_ui_row_t g_mesh_row;

static void keep_row(void)
{
  g_mesh_row = g_show.content.list.rows[0];
  open_first();
}

static void echo_bytes(void)
{
  text("Hej \xc5\xbc", true);
}

static void states_changed(void)
{
  static pnut_messages_change_t msg;

  g_mesh_shows = g_shows;
  g_mesh_reads = g_nreads;
  memset(&msg, 0, sizeof(msg));
  msg.seq    = 1;
  msg.states = true;
  assert_int_equal(pnut_messages_change_publish(g_change, &msg), 0);
}

static void test_msgapp_mesh(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep_row },
    { 500, echo_bytes },
    { 600, submit },
    { 800, states_changed },
    { 1000, NULL },
  };

  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;

  g_mesh    = true;
  g_sent_as = PNUT_MESSAGES_MESSAGE_STATUS_FAILED;
  run(steps, 5);
  assert_int_equal(strlen(g_mesh_row.title), 47);
  assert_memory_equal(g_mesh_row.title, TITLE, 47);
  assert_string_equal(g_show.title, g_mesh_row.title);
  assert_string_equal(c->field.via, "Example mesh, lo");
  assert_string_equal(c->field.via_icon, "lora");
  assert_string_equal(c->field.hint, "0/150");
  assert_false(c->bubbles[4].out);
  assert_int_equal(strlen(c->bubbles[4].from), 31);
  assert_memory_equal(c->bubbles[4].from, SENDER, 31);
  assert_string_equal(c->bubbles[4].icon, "lora");
  assert_string_equal(g_updates[0].change.hint, "6/150");
  assert_int_equal(g_sends, 1);
  assert_string_equal(g_send.transport, "org.example.mesh");
  assert_int_equal(updated(PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG)->
                   change.bubble.mark, PNUT_UI_BUBBLE_MARK_FAILED);
  assert_int_equal(g_ways_asked, 2);
  assert_int_equal(g_shows, g_mesh_shows);
  assert_int_equal(g_nreads, g_mesh_reads);
}

/****************************************************************************
 * Name: test_msgapp_read_only
 *
 * Description:
 *   A conversation whose transport was removed: its messages, and nowhere
 *   to write; the same when the app is started again in it.
 ****************************************************************************/

static void test_msgapp_read_only(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 600, NULL },
  };

  static const struct step_s resumed[] =
  {
    { 600, NULL },
  };

  g_mesh = g_read_only = true;
  run(steps, 2);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(g_show.content.conversation.bubbles_count, 6);
  assert_false(g_show.content.conversation.has_field);
  assert_true(g_show.middle_off);

  g_reason     = PNUT_UI_WELCOME_REASON_RESUMED;
  g_token.size = g_resume.token.size;
  memcpy(g_token.bytes, g_resume.token.bytes, g_token.size);
  memset(&g_show, 0, sizeof(g_show));
  run(resumed, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_memory_equal(g_show.title, TITLE, 47);
  assert_false(g_show.content.conversation.has_field);
}

/****************************************************************************
 * Name: test_msgapp_injected_send
 *
 * Description:
 *   The composer's text submitted from the developer shell's keys: no SMS,
 *   the composer kept as it is; the same submitted by hand: sent once.
 ****************************************************************************/

static int g_shell_sends;         /* Sent after the shell's submit */
static bool g_kept;               /* No draft cleared after it */

static void submit_injected(void)
{
  g_injected = true;
  submit();
}

static void submit_by_hand(void)
{
  g_shell_sends = g_sends;
  g_kept = updated(PNUT_UI_UPDATE_REQUEST_DRAFT_TAG) == NULL;
  g_injected = false;
  submit();
}

static void test_msgapp_injected_send(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, submit_injected },
    { 600, submit_by_hand },
    { 800, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_shell_sends, 0);
  assert_true(g_kept);
  assert_int_equal(g_sends, 1);
  assert_string_equal(g_send.text, "Hej");
  assert_non_null(updated(PNUT_UI_UPDATE_REQUEST_DRAFT_TAG));
}

/****************************************************************************
 * Name: test_msgapp_send_once
 *
 * Description:
 *   One send at a time: Enter again before Messages answered the first
 *   sends nothing more (the same SMS twice would cost, and reach a
 *   person twice).  A send not answered in time says so ("Not
 *   confirmed": Messages may have queued it), the reply kept; a refusal
 *   says "Not sent", and why when it is a character that its transport does
 *   not take, which may not show.
 ****************************************************************************/

static void submit_held(void)
{
  g_hold_send = true;
  submit();
}

static void release_send(void)
{
  pnut_messages_sent_t out;

  memset(&out, 0, sizeof(out));
  out.conversation = 10;
  out.message = 999;
  pnut_messages_send_reply(&g_msgs, &g_send_held, PNUT_STATUS_OK, &out);
}

static void test_msgapp_send_once(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, submit_held },
    { 500, submit },                      /* Enter again: not sent */
    { 600, release_send },
    { 700, submit },                      /* After the answer: sent */
    { 900, NULL },
  };

  int bubbles = 0;
  int i;

  run(steps, 6);
  assert_int_equal(g_sends, 2);
  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG)
        {
          bubbles++;
        }
    }

  assert_int_equal(bubbles, 2);           /* One for each send taken */
}

static void submit_late(void)
{
  g_send_status = PNUT_STATUS_TIMEOUT;
  submit();
}

static void test_msgapp_send_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, submit_late },
    { 600, NULL },
  };

  run(steps, 3);
  assert_int_equal(g_sends, 1);
  assert_null(updated(PNUT_UI_UPDATE_REQUEST_DRAFT_TAG));
  assert_string_equal(updated(PNUT_UI_UPDATE_REQUEST_HINT_TAG)->change.hint,
                      "Not confirmed");
}

static void submit_bad(void)
{
  g_send_status = PNUT_STATUS_INVALID;
  g_send_code   = PNUT_MESSAGES_ERROR_CODE_BAD_TEXT;
  submit();
}

static void test_msgapp_send_bad(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, submit_bad },
    { 600, NULL },
  };

  run(steps, 3);
  assert_int_equal(g_sends, 1);
  assert_null(updated(PNUT_UI_UPDATE_REQUEST_DRAFT_TAG));
  assert_string_equal(updated(PNUT_UI_UPDATE_REQUEST_HINT_TAG)->change.hint,
                      "Not sent: character not allowed");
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
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(1),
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

/****************************************************************************
 * Name: test_msgapp_inbox_moved
 *
 * Description:
 *   A key on the inbox acts on the conversation it was pressed on, also
 *   when a message came meanwhile and the inbox was read and shown again
 *   in a new order: rows are named by their conversation, not their
 *   place.  The Confirm names the conversation.
 ****************************************************************************/

static uint32_t g_row_ninth;
static uint32_t g_row_eighth;

static void keep_rows(void)
{
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  g_row_ninth = g_show.content.list.rows[1].id;
  g_row_eighth = g_show.content.list.rows[2].id;
}

static void new_conversation(void)
{
  pnut_messages_change_t m;

  g_nconvs = 11;
  memset(&m, 0, sizeof(m));
  m.conversation = 11;
  m.seq = 4;
  assert_int_equal(pnut_messages_change_publish(g_change, &m), 0);
}

static void delete_kept(void)
{
  assert_string_equal(g_show.content.list.rows[0].title, "+10000000011");
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, g_row_ninth,
        MSGAPP_OPT_DELETE);
}

static char g_question[97];

static void confirm_kept(void)
{
  strlcpy(g_question, g_show.content.confirm.question, sizeof(g_question));
  confirm();
}

static void open_kept(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_ROW_OPENED, g_row_eighth, 0);
}

static void test_msgapp_inbox_moved(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep_rows },
    { 350, new_conversation },            /* Read and shown again */
    { 550, delete_kept },
    { 650, confirm_kept },
    { 850, open_kept },
    { 1100, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_deletes, 1);
  assert_int_equal(g_delete.conversation, 9);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000008");
  assert_string_equal(g_question,
                      "Delete the conversation with +10000000009?");
  assert_string_equal(g_detail,
                      "All 9 messages are removed from this phone.");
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

/* The Confirm names the message: its words, as on screen; one of an
 * older page too
 */

static void remove_older(void)
{
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1002,
        MSGAPP_OPT_REMOVE);
}

static char g_detail_first[160];

static void keep_detail(void)
{
  strlcpy(g_detail_first, g_detail, sizeof(g_detail_first));
}

static void test_msgapp_remove_named(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, remove_message },
    { 550, keep_detail },
    { 600, cancel },
    { 650, ask_older },
    { 800, remove_older },
    { 900, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_sheets, 2);
  assert_string_equal(g_show.content.confirm.question,
                      "Delete this message?");
  assert_string_equal(g_detail_first,
                      "\xe2\x80\x9cMessage 1008\xe2\x80\x9d is removed from "
                      "this phone.");
  assert_string_equal(g_detail,
                      "\xe2\x80\x9cMessage 1002\xe2\x80\x9d is removed from "
                      "this phone.");
}

/* A long message: its first words, cut on a character, and an ellipsis */

static void test_msgapp_remove_long(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, remove_message },
    { 600, NULL },
  };

  g_long = true;
  run(steps, 3);
  assert_int_equal(g_sheets, 1);
  assert_true(strlen(g_detail) < 160);
  assert_memory_equal(g_detail, "\xe2\x80\x9c\xc5\xbc\xc5\xbc", 7);
  assert_non_null(strstr(g_detail, "\xc5\xbc\xe2\x80\xa6\xe2\x80\x9d is "
                                   "removed from this phone."));
}

/* From the composer, where no bubble is focused: the newest on screen,
 * named, is the one deleted once confirmed
 */

static void remove_from_composer(void)
{
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        MSGAPP_OPT_REMOVE);
}

static void test_msgapp_remove_composer(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, remove_from_composer },
    { 600, confirm },
    { 800, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_detail,
                      "\xe2\x80\x9cMessage 1009\xe2\x80\x9d is removed from "
                      "this phone.");
  assert_int_equal(g_deletes, 1);
  assert_int_equal(g_delete.conversation, 10);
  assert_int_equal(g_delete.message, 1009);
}

/****************************************************************************
 * Name: test_msgapp_remove_fresh
 *
 * Description:
 *   A message deleted in a thread of seven, six shown: the newest again
 *   (Messages tells of the delete) has the seventh, older than those on
 *   screen.  It is not put at the foot, below the newest; it comes with
 *   the older page, still asked for.
 ****************************************************************************/

static void remove_newest(void)
{
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1007,
        MSGAPP_OPT_REMOVE);
}

static void ask_older_five(void)
{
  page(MSGAPP_THREAD, 5);
}

/* Messages tells of the delete (messages.c's msg_after) */

static void told_deleted(void)
{
  pnut_messages_change_t m;

  memset(&m, 0, sizeof(m));
  m.conversation = 10;
  m.seq = 1;
  assert_int_equal(pnut_messages_change_publish(g_change, &m), 0);
}

static void test_msgapp_remove_fresh(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, remove_newest },
    { 450, confirm },
    { 550, told_deleted },
    { 700, ask_older_five },
    { 900, NULL },
  };

  int i;

  g_length = 7;
  run(steps, 6);
  assert_int_equal(g_delete.message, 1007);
  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG)
        {
          assert_int_not_equal(g_updates[i].change.bubble.id, 1001);
        }
    }

  assert_int_equal(g_nbubbles, 1);
  assert_int_equal(g_bubbles.first, 5);
  assert_int_equal(g_bubbles.bubbles_count, 1);
  assert_int_equal(g_bubbles.bubbles[0].id, 1001);
  assert_false(g_bubbles.more);
}

/****************************************************************************
 * Name: test_msgapp_window
 *
 * Description:
 *   A thread of 40: older pages keep coming past the 30 bubbles the
 *   system UI holds, the newest dropped for them (the owner's decision),
 *   so the next page reads on from the oldest held.  While the newest are
 *   gone, one arriving is not added; the system UI asking for them (Page,
 *   newer) shows the thread again, its newest.
 ****************************************************************************/

static void older_6(void)
{
  page(MSGAPP_THREAD, 6);
}

static void older_12(void)
{
  page(MSGAPP_THREAD, 12);
}

static void older_18(void)
{
  page(MSGAPP_THREAD, 18);
}

static void older_24(void)
{
  page(MSGAPP_THREAD, 24);
}

static void older_30(void)
{
  page(MSGAPP_THREAD, 30);
}

static int g_shows_window;
static uint32_t g_window_first;
static uint32_t g_window_last;

static void keep_window(void)
{
  g_shows_window = g_shows;
  g_window_first = g_bubbles.bubbles[0].id;
  g_window_last = g_bubbles.bubbles[g_bubbles.bubbles_count - 1].id;
}

static void arrive_far(void)
{
  pnut_messages_change_t m;

  g_arrived = true;
  memset(&m, 0, sizeof(m));
  m.conversation = 10;
  m.seq = 3;
  assert_int_equal(pnut_messages_change_publish(g_change, &m), 0);
}

static void ask_newest(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = MSGAPP_THREAD;
  ev.kind.page.newer = true;
  push(&ev);
}

static void test_msgapp_window(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, older_6 },
    { 500, older_12 },
    { 600, older_18 },
    { 700, older_24 },
    { 800, older_30 },                    /* The newest six dropped */
    { 900, older_30 },
    { 1000, keep_window },
    { 1100, arrive_far },
    { 1300, ask_newest },
    { 1500, NULL },
  };

  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;
  int i;

  g_length = 40;
  run(steps, 11);

  /* The sixth page: on from the fifth's oldest, 1005 */

  assert_int_equal(g_nbubbles, 6);
  assert_int_equal(g_window_first, 1001);
  assert_int_equal(g_window_last, 1004);

  /* The one arrived, newer than those held: not added */

  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG)
        {
          assert_int_not_equal(g_updates[i].change.bubble.id, 1041);
        }
    }

  /* The newest asked: the thread again, its newest */

  assert_int_equal(g_shows - g_shows_window, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(c->bubbles_count, 6);
  assert_int_equal(c->bubbles[0].id, 1036);
  assert_int_equal(c->bubbles[5].id, 1041);
  assert_true(c->more);
}

/****************************************************************************
 * Name: test_msgapp_page_not_taken
 *
 * Description:
 *   An older page the system UI drops (asked from elsewhere than the
 *   bubbles it holds: one came or went meanwhile) changes nothing in the
 *   app: whether older ones are left stays as the pages taken said, so
 *   the page asked again from the bubbles held comes, with the last three.
 ****************************************************************************/

static void older_5(void)
{
  page(MSGAPP_THREAD, 5);
}

/* The pages sent so far, and the last */

static int g_nanswers;
static pnut_ui_bubbles_request_t g_answer;

static void keep_answer(void)
{
  g_nanswers = g_nbubbles;
  g_answer = g_bubbles;
}

static void test_msgapp_page_not_taken(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, older_5 },                     /* Six held: not taken */
    { 500, keep_answer },
    { 600, older_6 },
    { 800, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_nanswers, 1);
  assert_int_equal(g_answer.first, 5);

  assert_int_equal(g_nbubbles, 2);
  assert_int_equal(g_bubbles.first, 6);
  assert_int_equal(g_bubbles.bubbles_count, 3);
  assert_int_equal(g_bubbles.bubbles[0].id, 1001);
  assert_int_equal(g_bubbles.bubbles[2].id, 1003);
  assert_false(g_bubbles.more);
}

/****************************************************************************
 * Name: test_msgapp_page_busy
 *
 * Description:
 *   Every page asked is answered (an answer owed, as a page of rows is:
 *   the system UI waits for it, and its W asks no more until it came):
 *   one asked while another read is out (the newest again, after a
 *   change) is answered at once, empty, older ones still left; W again
 *   then reads it.
 ****************************************************************************/

static void change_held(void)
{
  g_hold_reads = 1;
  told_deleted();                         /* The newest read again */
}

static void test_msgapp_page_busy(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, change_held },
    { 500, older_6 },
    { 550, keep_answer },
    { 600, release_reads },
    { 700, older_6 },
    { 900, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_nanswers, 1);
  assert_int_equal(g_answer.first, 6);
  assert_int_equal(g_answer.bubbles_count, 0);
  assert_true(g_answer.more);

  assert_int_equal(g_nbubbles, 2);
  assert_int_equal(g_bubbles.first, 6);
  assert_int_equal(g_bubbles.bubbles_count, 3);
  assert_int_equal(g_bubbles.bubbles[0].id, 1001);
  assert_false(g_bubbles.more);
}

/****************************************************************************
 * Name: test_msgapp_page_none_left
 *
 * Description:
 *   A page asked with none left above the oldest held is answered, empty,
 *   none left.
 ****************************************************************************/

static void older_9(void)
{
  page(MSGAPP_THREAD, 9);
}

static void test_msgapp_page_none_left(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, older_6 },                     /* The last three */
    { 500, older_9 },
    { 700, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_nbubbles, 2);
  assert_int_equal(g_bubbles.first, 9);
  assert_int_equal(g_bubbles.bubbles_count, 0);
  assert_false(g_bubbles.more);
}

/****************************************************************************
 * Name: test_msgapp_page_failed
 *
 * Description:
 *   An older page that cannot be read (Messages refused, or did not answer
 *   in time) is answered all the same, empty, older ones still left; W
 *   again reads it once Messages can.
 ****************************************************************************/

static void reads_fail(void)
{
  g_read_fail = 10;
}

static void reads_heal(void)
{
  g_read_fail = 0;
}

static void test_msgapp_page_failed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, reads_fail },
    { 450, older_6 },
    { 550, keep_answer },
    { 600, reads_heal },
    { 700, older_6 },
    { 900, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_nanswers, 1);
  assert_int_equal(g_answer.first, 6);
  assert_int_equal(g_answer.bubbles_count, 0);
  assert_true(g_answer.more);

  assert_int_equal(g_nbubbles, 2);
  assert_int_equal(g_bubbles.bubbles_count, 3);
  assert_int_equal(g_bubbles.bubbles[0].id, 1001);
}

/****************************************************************************
 * Name: test_msgapp_page_unreachable
 *
 * Description:
 *   Messages gone, so no read can even be asked: an older page is answered
 *   all the same, empty; the newest asked (Page, newer), which a Show of
 *   the thread answers, gets the inbox's "Couldn't read messages", as a
 *   thread that cannot be read does.
 ****************************************************************************/

static void messages_gone(void)
{
  pnut_messages_close(&g_msgs);
}

static int g_shows_gone;

static void keep_shows(void)
{
  keep_answer();
  g_shows_gone = g_shows;
}

static void test_msgapp_page_unreachable(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, messages_gone },
    { 500, older_6 },
    { 600, keep_shows },
    { 700, ask_newest },
    { 900, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_nanswers, 1);
  assert_int_equal(g_answer.first, 6);
  assert_int_equal(g_answer.bubbles_count, 0);
  assert_true(g_answer.more);

  assert_int_equal(g_shows - g_shows_gone, 1);
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_show.content.empty.heading,
                      "Couldn\xe2\x80\x99t read messages");
}

/****************************************************************************
 * Name: test_msgapp_window_unread
 *
 * Description:
 *   A message the owner is to read arriving while the newest are dropped
 *   for older pages: not on screen, so not marked read (the inbox would
 *   show it read, its notification gone); the newest asked back shows it,
 *   and marks it read then.
 ****************************************************************************/

static int g_marks_window;
static int g_marks_arrived;

static void keep_marks(void)
{
  g_marks_window = g_marks;
}

static void keep_marks_arrived(void)
{
  g_marks_arrived = g_marks;
}

static void test_msgapp_window_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, older_6 },
    { 500, older_12 },
    { 600, older_18 },
    { 700, older_24 },
    { 800, older_30 },                    /* The newest six dropped */
    { 900, older_30 },
    { 1000, keep_marks },
    { 1100, arrive_far },                 /* 1040, the owner's to read */
    { 1200, keep_marks_arrived },
    { 1300, ask_newest },
    { 1500, NULL },
  };

  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;

  g_length = 39;
  run(steps, 12);
  assert_int_equal(g_marks_window, 1);    /* As the thread opened */
  assert_int_equal(g_marks_arrived, 1);   /* Not on screen: not read */

  /* The newest asked: shown, marked read up to the one arrived */

  assert_int_equal(c->bubbles[5].id, 1040);
  assert_false(c->bubbles[5].out);
  assert_int_equal(g_marks, 2);
  assert_int_equal(g_mark.conversation, 10);
  assert_int_equal(g_mark.upto, 1040);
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
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(2), 0);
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
  assert_int_equal(g_focus, row_at(2));   /* The third, conversation 8 */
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
 * Name: test_msgapp_notified
 *
 * Description:
 *   Started for one of its notifications (RFC 0020): the conversation the
 *   action names, at once; one no longer there, the inbox.
 ****************************************************************************/

static void test_msgapp_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "open");
  g_action_conv = 4;
  run(steps, 1);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000004");
}

static void test_msgapp_notified_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "open");
  g_action_conv = 99;
  run(steps, 1);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
}

/* Brought back by one, or open: Notified, with the action */

static void shown_notified(void)
{
  pnut_ui_event_t ev;
  uint64_t id = 4;

  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, "open");
  memcpy(ev.kind.notified.action_data.bytes, &id, 8);
  ev.kind.notified.action_data.size = 8;
  ev.kind.notified.notification = 77;
  push(&ev);
}

static void test_msgapp_shown_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, shown_notified },
    { 700, NULL },
  };

  run(steps, 2);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000004");
}

/****************************************************************************
 * Name: test_msgapp_warm_notified
 *
 * Description:
 *   Kept warm in a thread, brought back by a notification: Shown, then
 *   Notified at once, while Shown's read of the thread (pages of two) is
 *   still out.  Only the notified conversation is shown, once, its six
 *   newest in order, marked read up to its newest; for the same
 *   conversation, and for another while the inbox takes longer to read
 *   than the thread.
 ****************************************************************************/

static uint64_t g_notify_conv;
static int g_shows_warm;

static void warm_notified(void)
{
  pnut_ui_event_t ev;

  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  g_shows_warm = g_shows;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_SHOWN_TAG;
  push(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, "open");
  memcpy(ev.kind.notified.action_data.bytes, &g_notify_conv, 8);
  ev.kind.notified.action_data.size = 8;
  ev.kind.notified.notification = 77;
  push(&ev);
}

static void warm_check(FAR const char *peer, uint64_t conv)
{
  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;
  int i;

  assert_int_equal(g_shows - g_shows_warm, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, peer);
  assert_int_equal(c->bubbles_count, 6);
  for (i = 0; i < 6; i++)
    {
      assert_int_equal(c->bubbles[i].id, conv * 100 + 4 + i);
    }

  assert_int_equal(g_mark.conversation, conv);
  assert_int_equal(g_mark.upto, conv * 100 + 9);
}

static void test_msgapp_warm_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, warm_notified },
    { 900, NULL },
  };

  g_unread = 2;
  g_notify_conv = 10;
  run(steps, 3);
  warm_check("+10000000010", 10);
}

static void test_msgapp_warm_notified_other(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 500, warm_notified },
    { 900, NULL },
  };

  /* An inbox read longer than the thread's: the thread Shown read again
   * is never shown
   */

  g_nconvs = 40;
  g_unread = 2;
  g_notify_conv = 4;
  run(steps, 3);
  warm_check("+10000000004", 4);
}

/****************************************************************************
 * Name: test_msgapp_mark_then_open
 *
 * Description:
 *   Inbox > Options > Mark read on a conversation, then another opened
 *   while that read is still out: the read is dropped as its answer comes,
 *   the opened thread read then and shown alone, its six newest in order;
 *   the Mark read is not lost, its conversation marked up to the newest
 *   that answer had.
 ****************************************************************************/

static void mark_second(void)
{
  g_hold_reads = 2;
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(1),
        MSGAPP_OPT_READ);
}

static void test_msgapp_mark_then_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, mark_second },
    { 400, open_first },
    { 500, release_reads },
    { 900, NULL },
  };

  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;
  bool nine = false;
  int i;

  g_unread = 2;
  run(steps, 4);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000010");
  assert_int_equal(c->bubbles_count, 6);
  for (i = 0; i < 6; i++)
    {
      assert_int_equal(c->bubbles[i].id, 1004 + i);
    }

  assert_int_equal(g_mark.conversation, 10);
  assert_int_equal(g_mark.upto, 1009);
  for (i = 0; i < g_marks && i < 8; i++)
    {
      if (g_marked[i].conversation == 9)
        {
          assert_int_equal(g_marked[i].upto, 909);
          nine = true;
        }
    }

  assert_true(nine);
}

/* Two threads opened, one after the other, while the Mark read's read is
 * still out: the second open keeps the Mark read; only the last thread is
 * shown
 */

static void test_msgapp_mark_then_open_twice(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, mark_second },
    { 400, open_first },
    { 450, open_third },
    { 500, release_reads },
    { 900, NULL },
  };

  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;
  bool nine = false;
  int i;

  run(steps, 5);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000008");
  assert_int_equal(c->bubbles_count, 6);
  for (i = 0; i < 6; i++)
    {
      assert_int_equal(c->bubbles[i].id, 804 + i);
    }

  for (i = 0; i < g_marks && i < 8; i++)
    {
      assert_true(g_marked[i].conversation != 10);
      if (g_marked[i].conversation == 9)
        {
          assert_int_equal(g_marked[i].upto, 909);
          nine = true;
        }
    }

  assert_true(nine);
}

/* A Mark read asked while an older read is still dropped, then another
 * thread opened: its read was never sent, so the dropped answer (another
 * conversation's) marks nothing
 */

static void hold_change(void)
{
  pnut_messages_change_t m;

  g_hold_reads = 1;
  memset(&m, 0, sizeof(m));
  m.conversation = 10;
  m.seq = 1;
  assert_int_equal(pnut_messages_change_publish(g_change, &m), 0);
}

static void notified_gone(void)
{
  pnut_ui_event_t ev;
  uint64_t id = 99;

  assert_int_equal(g_nheld, 1);
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, "open");
  memcpy(ev.kind.notified.action_data.bytes, &id, 8);
  ev.kind.notified.action_data.size = 8;
  ev.kind.notified.notification = 77;
  push(&ev);
}

static void mark_second_now(void)
{
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(1),
        MSGAPP_OPT_READ);
}

static void test_msgapp_mark_unsent_then_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, hold_change },
    { 450, notified_gone },
    { 550, mark_second_now },
    { 600, open_first },
    { 700, release_reads },
    { 1000, NULL },
  };

  int i;

  run(steps, 7);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, "+10000000010");
  assert_int_equal(g_mark.conversation, 10);
  for (i = 0; i < g_marks && i < 8; i++)
    {
      assert_int_equal(g_marked[i].conversation, 10);
    }
}

/****************************************************************************
 * Name: test_msgapp_hidden
 *
 * Description:
 *   Kept warm behind (Hidden, R12): a message arriving in the thread open
 *   is shown, but not marked read; on top again (Shown), the thread is
 *   shown and read up to it.  Shown while the read the arrival began is
 *   still out: that read is dropped, the thread shown and marked once.  A
 *   thread whose first read ends behind: shown, marked once on top.
 ****************************************************************************/

static int g_marks_hidden;
static int g_shows_hidden;

static void hide(void)
{
  pnut_ui_event_t ev;

  g_marks_hidden = g_marks;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_HIDDEN_TAG;
  push(&ev);
}

static void arrive(void)
{
  pnut_messages_change_t m;

  g_arrived = true;
  memset(&m, 0, sizeof(m));
  m.conversation = 10;
  m.seq = 2;
  assert_int_equal(pnut_messages_change_publish(g_change, &m), 0);
}

static void arrive_held(void)
{
  g_hold_reads = 1;
  arrive();
}

static void show_again(void)
{
  pnut_ui_event_t ev;

  assert_int_equal(g_marks, g_marks_hidden);   /* Nothing marked behind */
  g_shows_hidden = g_shows;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_SHOWN_TAG;
  push(&ev);
}

static void hidden_check(void)
{
  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;

  assert_int_equal(g_shows - g_shows_hidden, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(c->bubbles_count, 6);
  assert_int_equal(c->bubbles[5].id, 1010);
  assert_int_equal(g_marks - g_marks_hidden, 1);
  assert_int_equal(g_mark.conversation, 10);
  assert_int_equal(g_mark.upto, 1010);
}

static void test_msgapp_hidden(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 450, hide },
    { 500, arrive },
    { 700, show_again },
    { 1000, NULL },
  };

  FAR const pnut_ui_update_request_t *u;

  run(steps, 5);

  /* Shown while behind: the bubble updated before Shown */

  u = updated(PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG);
  assert_non_null(u);
  assert_int_equal(u->change.bubble.id, 1010);
  hidden_check();
}

static void test_msgapp_hidden_reading(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 450, hide },
    { 500, arrive_held },
    { 600, show_again },
    { 700, release_reads },
    { 1000, NULL },
  };

  run(steps, 6);
  hidden_check();
}

static void hold_open(void)
{
  g_hold_reads = 1;
  open_first();
}

static void test_msgapp_hidden_opening(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, hold_open },
    { 400, hide },
    { 500, release_reads },
    { 700, show_again },
    { 1000, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_shows - g_shows_hidden, 1);
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(g_marks, 1);
  assert_int_equal(g_mark.conversation, 10);
  assert_int_equal(g_mark.upto, 1009);
}

/****************************************************************************
 * Name: test_msgapp_covered_notified
 *
 * Description:
 *   A thread open, the notification centre over it (Hidden), then Open on
 *   a notification of the app from the centre: Shown, then Notified, as
 *   the system UI sends them (R36).  The notified conversation is shown,
 *   once, and marked read: nothing stays held from behind.
 ****************************************************************************/

static void test_msgapp_covered_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, hide },
    { 500, warm_notified },
    { 900, NULL },
  };

  g_unread = 2;
  g_notify_conv = 4;
  run(steps, 4);
  warm_check("+10000000004", 4);
}

/****************************************************************************
 * Name: test_msgapp_draft
 *
 * Description:
 *   The reply typed in a thread (R54): kept from the composer's live
 *   echoes, and given back in the composer, counted, with every Show of
 *   that thread again, so that it outlives Hidden and Shown (the centre,
 *   the SIM PIN, Home and back); an echo that comes after Hidden counts
 *   too.  It belongs to that thread: another thread opened clears it, and
 *   the first thread opened again has none.
 ****************************************************************************/

#define DRAFT  "Jutro o 18?"              /* 11 GSM characters */

static void echo_draft(void)
{
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  text(DRAFT, true);
}

static void draft_in(FAR const char *peer, FAR const char *draft,
                     FAR const char *hint)
{
  FAR const pnut_ui_conversation_t *c = &g_show.content.conversation;

  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_string_equal(g_show.title, peer);
  assert_true(c->has_field);
  assert_string_equal(c->field.text, draft);
  assert_string_equal(c->field.hint, hint);
}

/* Shown again, once: the reply kept in its composer */

static void draft_back(void)
{
  assert_int_equal(g_shows - g_shows_hidden, 1);
  draft_in("+10000000010", DRAFT, "11/160");
}

static void draft_other(void)
{
  draft_in("+10000000008", "", "0/160");
}

static void draft_gone(void)
{
  draft_in("+10000000010", "", "0/160");
}

static void test_msgapp_draft(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, hide },
    { 500, show_again },
    { 700, draft_back },
    { 710, back_thread },
    { 900, open_third },
    { 1100, draft_other },
    { 1110, back_thread },
    { 1300, open_first },
    { 1500, draft_gone },
    { 1600, NULL },
  };

  run(steps, 12);
}

/* The UI's last echo, sent as the screen went behind, after Hidden */

static void test_msgapp_draft_late_echo(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, hide },
    { 450, echo_draft },
    { 500, show_again },
    { 700, draft_back },
    { 800, NULL },
  };

  run(steps, 6);
}

/* Letters typed between Shown and the thread shown again (Messages reads
 * it meanwhile): their echo counts, so the Show gives them back, not the
 * older reply; an Enter then is sent
 */

#define DRAFT_MORE  "Jutro o 18? ok"

static void shown_typing(void)
{
  show_again();
  text(DRAFT_MORE, true);
}

static void draft_more(void)
{
  assert_int_equal(g_shows - g_shows_hidden, 1);
  draft_in("+10000000010", DRAFT_MORE, "14/160");
}

static void test_msgapp_draft_shown_echo(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, hide },
    { 500, shown_typing },
    { 700, draft_more },
    { 800, NULL },
  };

  run(steps, 6);
}

static void shown_sending(void)
{
  show_again();
  text(DRAFT_MORE, false);
}

static void test_msgapp_draft_shown_send(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, hide },
    { 500, shown_sending },
    { 800, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_shows - g_shows_hidden, 1);
  assert_int_equal(g_sends, 1);
  assert_string_equal(g_send.text, DRAFT_MORE);
}

/* Open from the centre on a notification of the thread open beneath it
 * (Shown, then Notified): that thread shown once, with the reply; one of
 * another conversation opens that thread, empty, and the reply is gone
 */

static void notify_conv(uint64_t id)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, "open");
  memcpy(ev.kind.notified.action_data.bytes, &id, 8);
  ev.kind.notified.action_data.size = 8;
  ev.kind.notified.notification = 78;
  push(&ev);
}

static void draft_notified(void)
{
  assert_int_equal(g_shows - g_shows_warm, 1);
  draft_in("+10000000010", DRAFT, "11/160");
}

static void notify_fourth(void)
{
  notify_conv(4);
}

static void draft_fourth(void)
{
  draft_in("+10000000004", "", "0/160");
}

static void notify_tenth(void)
{
  notify_conv(10);
}

static void test_msgapp_draft_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, hide },
    { 500, warm_notified },
    { 900, draft_notified },
    { 910, notify_fourth },
    { 1300, draft_fourth },
    { 1310, notify_tenth },
    { 1700, draft_gone },
    { 1800, NULL },
  };

  g_notify_conv = 10;
  run(steps, 10);
}

/* Back in the thread, then that thread opened again: the reply is still
 * its own
 */

static void draft_reopened(void)
{
  draft_in("+10000000010", DRAFT, "11/160");
}

static void test_msgapp_draft_reopened(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, back_thread },
    { 650, open_first },
    { 850, draft_reopened },
    { 900, NULL },
  };

  run(steps, 6);
}

/* Back in the thread, then Inbox > Options > Mark read on another
 * conversation (which reads that one, without opening it), then the
 * thread opened again: the reply is still its own
 */

static void test_msgapp_draft_marked(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, back_thread },
    { 650, mark_second_now },
    { 850, open_first },
    { 1050, draft_reopened },
    { 1100, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_marked[1].conversation, 9);  /* The Mark read's */
}

/* Sent: the reply goes with it.  A send refused keeps what was submitted
 * in the composer, the text after the last echo too.
 */

static void submit_draft(void)
{
  text(DRAFT, false);
}

static void echo_part(void)
{
  text("Jutro o", true);
}

static void refuse_submit(void)
{
  g_send_status = PNUT_STATUS_UNAVAILABLE;
  submit_draft();
}

static void draft_none(void)
{
  assert_int_equal(g_shows - g_shows_hidden, 1);
  draft_gone();
}

static void test_msgapp_draft_sent(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, submit_draft },
    { 550, hide },
    { 600, show_again },
    { 800, draft_none },
    { 810, echo_part },
    { 850, refuse_submit },
    { 950, hide },
    { 1000, show_again },
    { 1200, draft_back },
    { 1300, NULL },
  };

  run(steps, 12);
  assert_int_equal(g_sends, 2);
  assert_string_equal(updated(PNUT_UI_UPDATE_REQUEST_HINT_TAG)->change.hint,
                      "Not sent");
}

/* A message of the thread deleted keeps the reply; the conversation
 * deleted takes it
 */

static void delete_first(void)
{
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(0),
        MSGAPP_OPT_DELETE);
}

static void test_msgapp_draft_deleted(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, echo_draft },
    { 450, remove_message },
    { 500, confirm },
    { 550, hide },
    { 600, show_again },
    { 800, draft_back },
    { 810, back_thread },
    { 1000, delete_second },
    { 1050, confirm },
    { 1250, open_first },
    { 1450, draft_reopened },
    { 1460, back_thread },
    { 1650, delete_first },
    { 1700, confirm },
    { 1900, open_first },
    { 2100, draft_gone },
    { 2200, NULL },
  };

  run(steps, 18);
  assert_int_equal(g_deletes, 3);
  assert_int_equal(g_delete.conversation, 10);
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
 * Name: test_msgapp_whole
 *
 * Description:
 *   Enter on a bubble (the owner's decision, 2026-12): its message read
 *   again, whole, from the page that starts with it, shown in the
 *   Editor's read-only mode, titled by the peer, its 700 bytes written
 *   down after the Show (the bubble held 320); Shown: shown again; Back:
 *   the thread again.  The newest bubble's: read from the newest.
 ****************************************************************************/

static char g_expect[701];

static void open_1006(void)
{
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_true(g_show.content.conversation.bubbles[2].cut);
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1006, 0);
}

static void whole_shown(void)
{
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  assert_string_equal(g_show.title, "+10000000010");
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_EDITOR_TAG);
  assert_true(g_show.content.editor.read_only);
  assert_int_equal(g_show.content.editor.size, 700);
  longer(1006, g_expect);
  assert_string_equal(g_down, g_expect);
  hide();
  show_again();
}

static void whole_back(void)
{
  assert_int_equal(g_shows - g_shows_hidden, 1);
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  assert_string_equal(g_down, g_expect);
  input(MSGAPP_MESSAGE, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void open_newest(void)
{
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(g_show.content.conversation.bubbles_count, 6);
  assert_int_equal(g_leaves, 0);
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1009, 0);
}

static void test_msgapp_whole(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, open_1006 },
    { 500, whole_shown },
    { 600, whole_back },
    { 700, open_newest },
    { 900, NULL },
  };

  g_longer = 1006;
  run(steps, 6);
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  assert_string_equal(g_down, "Message 1009");
}

/****************************************************************************
 * Name: test_msgapp_whole_window
 *
 * Description:
 *   The newest bubble held while newer ones were dropped for older pages:
 *   its message read after the last dropped, in one page.  Enter while
 *   another read is out (the newest read again, as one arrived): read
 *   once that is done.
 ****************************************************************************/

static void open_1034(void)
{
  assert_int_equal(g_nbubbles, 5);      /* The newest six dropped */
  g_hold_reads = 1;
  arrive_far();                         /* The newest read again: held */
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1034, 0);
}

static void release_one(void)
{
  assert_int_equal(g_nheld, 1);
  assert_int_equal(g_held_in[0].after, 0);
  release_reads();
}

static void test_msgapp_whole_window(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, older_6 },
    { 500, older_12 },
    { 600, older_18 },
    { 700, older_24 },
    { 800, older_30 },
    { 900, open_1034 },
    { 1000, release_one },
    { 1300, NULL },
  };

  g_length = 40;
  g_longer = 1034;
  run(steps, 9);
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  longer(1034, g_expect);
  assert_string_equal(g_down, g_expect);
  assert_int_equal(g_afters[g_nreads - 1], 1035);   /* One page */
}

/****************************************************************************
 * Name: test_msgapp_whole_left
 *
 * Description:
 *   The thread left (Back) while its message is read whole: the read's
 *   answer dropped, nothing shown over the inbox, and a Mark read chosen
 *   in the inbox meanwhile still done.  Enter while another read is out,
 *   then Back: never read (the owed one forgotten).
 ****************************************************************************/

static void open_1006_held(void)
{
  g_hold_reads = 1;
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1006, 0);
}

static void back_held(void)
{
  assert_int_equal(g_nheld, 1);
  assert_int_equal(g_held_in[0].after, 1007);     /* From the next newer */
  back_thread();
}

static void mark_ninth(void)
{
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  input(MSGAPP_INBOX, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(1),
        MSGAPP_OPT_READ);
}

static void test_msgapp_whole_left(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, open_1006_held },
    { 500, back_held },
    { 550, mark_ninth },
    { 600, release_reads },
    { 800, NULL },
  };

  g_longer = 1006;
  g_unread = 2;
  run(steps, 6);
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  assert_int_equal(g_editors, 0);
  assert_int_equal(g_mark.conversation, 9);
  assert_int_equal(g_mark.upto, 909);
}

static int g_reads_owed;

static void fresh_held(void)
{
  g_hold_reads = 1;
  arrive_far();                         /* The newest read again: held */
}

static void owe_1006(void)
{
  assert_int_equal(g_nheld, 1);
  g_reads_owed = g_nreads;
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1006, 0);
}

static void test_msgapp_whole_owed_left(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, fresh_held },
    { 450, owe_1006 },
    { 500, back_thread },
    { 600, release_reads },
    { 800, NULL },
  };

  int n = 0;
  int i;

  g_longer = 1006;
  run(steps, 6);
  assert_int_equal(g_show.screen, MSGAPP_INBOX);
  assert_int_equal(g_editors, 0);

  /* The newest read again: its pages after 0 (held), 1009 and 1007; the
   * message owed (after 1007 too) never read
   */

  for (i = g_reads_owed; i < g_nreads; i++)
    {
      n += g_afters[i] == 1007;
    }

  assert_int_equal(n, 1);
}

/****************************************************************************
 * Name: test_msgapp_whole_asking
 *
 * Description:
 *   Options > Remove on a bubble while a message is read whole: the
 *   question stays, the message never shown over it.
 ****************************************************************************/

static void remove_held(void)
{
  assert_int_equal(g_nheld, 1);
  remove_message();
}

static void test_msgapp_whole_asking(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, open_1006_held },
    { 500, remove_held },
    { 600, release_reads },
    { 800, NULL },
  };

  g_longer = 1006;
  run(steps, 5);
  assert_int_equal(g_show.screen, MSGAPP_SHEET);
  assert_int_equal(g_editors, 0);
}

/****************************************************************************
 * Name: test_msgapp_whole_writing
 *
 * Description:
 *   The text of a message read whole still being written down: Enter on
 *   another bubble meanwhile (after Back) reads it again once the text
 *   is down, and shows it; Shown meanwhile shows the message again once
 *   it is down.
 ****************************************************************************/

static void open_1006_slow(void)
{
  g_hold_text = true;
  open_1006();
}

static void back_writing(void)
{
  assert_true(g_text_held);
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  input(MSGAPP_MESSAGE, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void open_1005(void)
{
  assert_int_equal(g_show.screen, MSGAPP_THREAD);
  assert_int_equal(g_editors, 1);
  input(MSGAPP_THREAD, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1005, 0);
}

static void release_1005(void)
{
  assert_int_equal(g_editors, 1);       /* Waiting for the text before */
  release_text();
}

static void test_msgapp_whole_writing(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, open_1006_slow },
    { 500, back_writing },
    { 600, open_1005 },
    { 700, release_1005 },
    { 900, NULL },
  };

  g_longer = 1006;
  run(steps, 6);
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  assert_int_equal(g_editors, 2);
  assert_string_equal(g_down, "Message 1005");
}

static void hidden_writing(void)
{
  assert_true(g_text_held);
  hide();
  show_again();
}

static void release_shown(void)
{
  assert_int_equal(g_editors, 1);       /* Not while it is written */
  release_text();
}

static void test_msgapp_whole_shown_writing(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 400, open_1006_slow },
    { 500, hidden_writing },
    { 600, release_shown },
    { 800, NULL },
  };

  g_longer = 1006;
  run(steps, 5);
  assert_int_equal(g_show.screen, MSGAPP_MESSAGE);
  assert_int_equal(g_editors, 2);
  longer(1006, g_expect);
  assert_string_equal(g_down, g_expect);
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
    cmocka_unit_test_setup_teardown(test_msgapp_unread, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_resumed_gone, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_thread, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_opened_marks, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_send, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_injected_send, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_send_once, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_send_late, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_send_bad, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_delete_one, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_inbox_moved, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_remove, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_remove_named, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_remove_long, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_remove_composer, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_remove_fresh, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_window, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole_window, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole_left, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole_owed_left, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole_asking, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole_writing, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_whole_shown_writing, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_page_not_taken, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_page_busy, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_page_none_left, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_page_failed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_page_unreachable, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_window_unread, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_back, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_resumed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_mesh, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_read_only, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_notified, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_notified_gone, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_shown_notified, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_warm_notified, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_warm_notified_other, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_covered_notified, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_mark_then_open, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_mark_then_open_twice,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_mark_unsent_then_open, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_hidden, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_hidden_reading, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_hidden_opening, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft, setup, teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_late_echo, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_shown_echo, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_shown_send, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_notified, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_reopened, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_marked, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_sent, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_draft_deleted, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_msgapp_changed, setup, teardown),
  };

  return cmocka_run_group_tests_name("msgapp", tests, NULL, NULL);
}
