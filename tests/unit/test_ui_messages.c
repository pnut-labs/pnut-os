/****************************************************************************
 * pnut-os/tests/unit/test_ui_messages.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Messages app's screens as the system UI draws them, kept as
 * tests/screens/messages-*.  The inbox and a thread: the app itself, beside
 * the system UI on one loop, against a fake Messages with made-up
 * conversations, led by the owner's keys.  A message read whole (Enter on
 * its bubble): built by the app's own code (msgapp_build_whole()), its text
 * written down after the Show as the app's edtext.c does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "keymap.h"
#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A message longer than its bubble holds (320 bytes of it): 562 */

#define SATURDAY \
  "Plan for Saturday, since the group chat is a mess: we meet at the " \
  "station at 06:30, the bus to Base camp leaves at 06:40 sharp and the " \
  "next one is not until 09:15. Bring 2 l of water, a head torch and " \
  "something warm for the evening, it drops to 4\xc2\xb0" "C up there. " \
  "Ada Example has the stove and the gas, I have the tent and the " \
  "first-aid kit. If the weather turns we take the lower trail by the " \
  "lake instead: it adds an hour but it is sheltered. No signal past " \
  "the hut, so keep your LoRa node on channel 2 and check in at 18:00. " \
  "Reply when you have read this, please!"

/* The mesh's transport, made up; a node's id, the mesh mockups' */

#define MESH  "org.example.mesh"
#define NODE \
  "7f3a0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"

/* The messages of the long thread, more than the 30 bubbles kept */

#define LONG_THREAD  40

#define DAY          (24 * 60)    /* In minutes */
#define COUNT(a)     ((int)(sizeof(a) / sizeof((a)[0])))

/* A message's status, going out (coming in: read, or unread) */

#define QUEUED       PNUT_MESSAGES_MESSAGE_STATUS_QUEUED
#define SENT         PNUT_MESSAGES_MESSAGE_STATUS_SENT
#define DELIVERED    PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED
#define FAILED       PNUT_MESSAGES_MESSAGE_STATUS_FAILED
#define UNREAD       PNUT_MESSAGES_MESSAGE_STATUS_UNREAD
#define READ         PNUT_MESSAGES_MESSAGE_STATUS_READ

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A message, made up: coming in (UNREAD, READ) or the owner's, so many
 * minutes ago; who sent it, in a channel
 */

struct text_s
{
  int minutes;
  int status;
  FAR const char *text;
  FAR const char *sender;
};

/* A conversation, made up: its messages, the newest first */

struct talk_s
{
  FAR const char *transport;
  FAR const char *peer;
  FAR const char *title;          /* A channel's: a group */
  bool read_only;
  uint32_t unread;
  int ntexts;
  FAR const struct text_s *texts;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR
};

/* The app's state its screens are built from; its Editor's text written
 * down
 */

static FAR struct msgapp_s *g_d;
static struct edtext_s g_ed;
static int g_written;

/* The conversations, the one with the newest message first; the long one
 * goes round g_round's messages
 */

static const struct text_s g_ilse[] =
{
  { 4, UNREAD, "The bus is late, I am there at 15:10" },
  { 5, UNREAD, "Are you at the station yet?" },
  { 42, DELIVERED, "Yes, by the clock at the entrance" },
  { 45, READ, "Still on for today?" },
  { DAY + 300, DELIVERED, "See you tomorrow" }
};

static const struct text_s g_rowan[] =
{
  { 18, FAILED, "Can you bring the map?" },
  { 20, QUEUED, "And a torch, if you have one" },
  { 55, SENT, "I leave at six" },
  { 58, READ, "When do you leave?" },
  { 90, DELIVERED, "Packed and ready" }
};

static const struct text_s g_hut[] =
{
  { 31, UNREAD, "Snow on the upper trail, take the lower one", "Juniper" },
  { 34, SENT, "Is the trail open?" },
  { 50, READ, "Hut is open until Sunday", "Ridge hut" },
  { 52, READ, "Anyone near the lake?", "Rowan" }
};

static const struct text_s g_node[] =
{
  { 130, READ, "Testing from the tower" }
};

static const struct text_s g_round[] =
{
  { 0, READ, "Good, then we start from the lower car park" },
  { 0, DELIVERED, "Trail is dry up to the lake" },
  { 0, READ, "How is it up there?" },
  { 0, DELIVERED, "On the ridge" },
  { 0, READ, "Where are you now?" },
  { 0, DELIVERED, SATURDAY },
  { 0, READ, "Tell me the plan again" },
  { 0, SENT, "OK" }
};

static const struct text_s g_taxi[] =
{
  { 3 * DAY, READ, "Your car comes at 07:20. Reply STOP to cancel." }
};

static const struct text_s g_gone[] =
{
  { 9 * DAY, READ, "Battery low, going quiet", "Ilse" },
  { 9 * DAY + 3, DELIVERED, "Do you still hear me?" }
};

static const struct text_s g_old[] =
{
  { 400 * DAY, DELIVERED, "Happy new year!" }
};

static const struct talk_s g_talks[] =
{
  { "sms", "+10005550100", "", false, 2, COUNT(g_ilse), g_ilse },
  { "sms", "Rowan Example", "", false, 0, COUNT(g_rowan), g_rowan },
  { MESH, "ridge", "#ridge-hut", false, 1, COUNT(g_hut), g_hut },
  { MESH, NODE, "", false, 0, COUNT(g_node), g_node },
  { "sms", "+10005550101", "", false, 0, LONG_THREAD, g_round },
  { "sms", "Juniper Taxi", "", false, 0, COUNT(g_taxi), g_taxi },
  { "org.example.old", "lake", "#lake", true, 0, COUNT(g_gone), g_gone },
  { "sms", "+10005550102", "", false, 0, COUNT(g_old), g_old },
  { "sms", "+10005550103", "", false, 0, COUNT(g_old), g_old }
};

/* The fake Messages: how many of the conversations it has; whether it
 * refuses them; whether the app runs, to be stopped after
 */

static struct pnut_messages_server_s g_msgs;
static FAR struct pnut_publisher_s *g_change;
static int g_ntalks;
static bool g_refuses;
static bool g_runs;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void written(FAR struct edtext_s *ed, int status)
{
  g_written = status;
}

/* The message read whole: titled by its peer, its text in the Editor */

static void show_whole(void)
{
  strcpy(g_d->thread.peer, "+10005550100");
  strcpy(g_d->thread.transport, "sms");
  strlcpy(g_d->whole, SATURDAY, sizeof(g_d->whole));
  msgapp_build_whole(g_d);
  edtext_init(&g_ed, &g_app.client, NULL, 0, written, NULL, NULL);
  assert_int_equal(edtext_show(&g_ed, &g_d->show, g_d->whole,
                               strlen(g_d->whole)), 0);
}

static void page_on(void)
{
  key(' ', false);
}

/* The fake Messages: a conversation's id is its place in g_talks, from 1;
 * a message's that, and its place from the oldest, from 1
 */

static void talk_text(FAR const struct talk_s *t, int i,
                      FAR struct text_s *out)
{
  *out = t->texts[i % (t->texts == g_round ? COUNT(g_round) : t->ntexts)];
  if (t->texts == g_round)
    {
      out->minutes = 2 * DAY + 37 * i;
    }
}

static void msgs_convs(FAR struct pnut_messages_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_messages_page_request_t *in,
                       FAR void *arg)
{
  static pnut_messages_conversations_t out;
  FAR pnut_messages_conversation_t *c;
  struct text_s text;
  int i;

  if (g_refuses)
    {
      pnut_messages_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                         PNUT_MESSAGES_ERROR_CODE_NONE, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  for (i = (int)in->after; i < g_ntalks &&
       out.conversations_count < COUNT(out.conversations); i++)
    {
      c = &out.conversations[out.conversations_count++];
      c->id = i + 1;
      strcpy(c->transport, g_talks[i].transport);
      strcpy(c->peer, g_talks[i].peer);
      strcpy(c->title, g_talks[i].title);
      c->group     = g_talks[i].title[0] != '\0';
      c->read_only = g_talks[i].read_only;
      c->count     = g_talks[i].ntexts;
      c->unread    = g_talks[i].unread;
      talk_text(&g_talks[i], 0, &text);
      strlcpy(c->latest, text.text, sizeof(c->latest));
      c->stored = FAKE_NOW - text.minutes * 60;
    }

  out.more = i < g_ntalks;
  pnut_messages_conversations_reply(server, req, PNUT_STATUS_OK, &out);
}

static void msgs_read(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_read_request_t *in,
                      FAR void *arg)
{
  static pnut_messages_page_t out;
  FAR const struct talk_s *t = &g_talks[in->conversation - 1];
  FAR pnut_messages_message_t *m;
  struct text_s text;
  int i = in->after == 0 ? 0 :
          t->ntexts + 1 - (int)(in->after - 1000 * in->conversation);

  memset(&out, 0, sizeof(out));
  for (; i < t->ntexts && out.messages_count < COUNT(out.messages); i++)
    {
      talk_text(t, i, &text);
      m = &out.messages[out.messages_count++];
      m->id     = 1000 * in->conversation + t->ntexts - i;
      m->status = text.status;
      m->out    = text.status != UNREAD && text.status != READ;
      m->stored = FAKE_NOW - text.minutes * 60;
      strcpy(m->text, text.text);
      if (text.sender != NULL)
        {
          strcpy(m->sender, text.sender);
        }
    }

  out.more = i < t->ntexts;
  pnut_messages_read_reply(server, req, PNUT_STATUS_OK, &out);
}

static void msgs_mark(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_mark_read_request_t *in,
                      FAR void *arg)
{
  pnut_messages_reply_t out;

  memset(&out, 0, sizeof(out));
  pnut_messages_mark_read_reply(server, req, PNUT_STATUS_OK, &out);
}

/* No text is taken: a character in it is not allowed */

static void msgs_send(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_send_request_t *in,
                      FAR void *arg)
{
  pnut_messages_fail(server, req, PNUT_STATUS_INVALID,
                     PNUT_MESSAGES_ERROR_CODE_BAD_TEXT, NULL);
}

/* SMS, and a mesh with 141 bytes for a channel; the third is gone */

static void msgs_ways(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_transports_request_t *in,
                      FAR void *arg)
{
  static pnut_messages_transports_t out;

  memset(&out, 0, sizeof(out));
  out.transports_count = 2;
  strcpy(out.transports[0].name, "sms");
  strcpy(out.transports[0].label, "SMS");
  strcpy(out.transports[0].icon, "messages");
  out.transports[0].has_direct  = true;
  out.transports[0].direct.max  = 255;
  out.transports[0].direct.unit = PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS;
  strcpy(out.transports[1].name, MESH);
  strcpy(out.transports[1].label, "Example");
  strcpy(out.transports[1].icon, "lora");
  out.transports[1].has_direct  = true;
  out.transports[1].direct.max  = 160;
  out.transports[1].has_group   = true;
  out.transports[1].group.max   = 141;
  pnut_messages_transports_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_messages_handlers_s g_msgs_handlers =
{
  .conversations = msgs_convs,
  .read          = msgs_read,
  .mark_read     = msgs_mark,
  .send          = msgs_send,
  .transports    = msgs_ways
};

static void serve_messages(FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_messages_serve(loop, MSGAPP_MESSAGES, 0,
                                       &g_msgs_handlers, NULL, &g_msgs),
                   0);
  assert_int_equal(pnut_messages_change_advertise(loop, &g_change), 0);
}

/* The app stopped as its program's loop would, and the fakes closed */

static void close_messages(void)
{
  if (g_runs)
    {
      g_runs = false;
      g_d->module.stop(&g_d->module, g_loop);
    }

  pnut_topic_unadvertise(g_change);
  pnut_messages_close(&g_msgs);
}

/* The app started, as its tile does: its module on the system UI's loop,
 * which runs, so that no module can be added to it
 */

static void start_app(void)
{
  host_start(&g_ui.host, MSGAPP_ID);
  g_d->module.loop  = g_loop;
  g_d->module.level = PNUT_LOG_INFO;
  g_runs = true;
  assert_int_equal(g_d->module.start(&g_d->module, g_loop), 0);
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void down(void)
{
  key('s', false);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void letter_x(void)
{
  key('x', false);
}

static void type_reply(void)
{
  FAR const char *p;

  for (p = "On my way, ten minutes"; *p != '\0'; p++)
    {
      key((unsigned char)*p, false);
    }
}

/* The counter is drawn with the screen's next change, as any quiet one */

static void type_more(void)
{
  key('!', false);
  key(KEYMAP_BACKSPACE, true);
}

/* From the composer to the newest bubble: Find held, and W; then, on the
 * bubbles, W alone, to the oldest held and past it
 */

static void bubble_up(void)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key('w', false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

static void climb(void)
{
  int i;

  for (i = g_d->nseen; i > 0; i--)
    {
      key('w', false);
    }
}

/* To a conversation of the inbox, the n-th, and into it */

static void open_talk(int n)
{
  while (n-- > 0)
    {
      down();
    }

  enter();
}

static void open_rowan(void)
{
  open_talk(1);
}

static void open_hut(void)
{
  open_talk(2);
}

static void open_long(void)
{
  open_talk(4);
}

static void open_gone(void)
{
  open_talk(6);
}

static void img_inbox(void)
{
  save("messages-inbox");
}

static void img_inbox_2(void)
{
  save("messages-inbox-2");
}

static void img_inbox_options(void)
{
  save("messages-inbox-options");
}

static void img_inbox_delete(void)
{
  save("messages-inbox-delete");
}

static void img_inbox_empty(void)
{
  save("messages-inbox-empty");
}

static void img_inbox_unread(void)
{
  save("messages-inbox-unreadable");
}

static void img_thread(void)
{
  save("messages-thread");
}

static void img_thread_typed(void)
{
  save("messages-thread-typed");
}

static void img_thread_refused(void)
{
  save("messages-thread-refused");
}

static void img_thread_failed(void)
{
  save("messages-thread-failed");
}

static void img_thread_options(void)
{
  save("messages-thread-options");
}

static void img_thread_delete(void)
{
  save("messages-thread-delete");
}

static void img_thread_channel(void)
{
  save("messages-thread-channel");
}

static void img_thread_removed(void)
{
  save("messages-thread-removed");
}

static void img_thread_long(void)
{
  save("messages-thread-long");
}

static void img_thread_older(void)
{
  save("messages-thread-older");
}

static void img_whole(void)
{
  save("messages-whole");
}

static void img_whole_2(void)
{
  save("messages-whole-2");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, MSGAPP_ID);
  g_manifest_name = "Messages";
  write_manifest(MSGAPP_ID, "messages", 6, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  msgapp_init(g_d);
  g_written = -1;
  g_ntalks  = COUNT(g_talks);
  g_refuses = false;
  g_runs    = false;
  return 0;
}

/* The app itself, with the fake Messages */

static int setup_app(void **state)
{
  setup(state);
  g_before = serve_messages;
  g_after  = close_messages;
  return 0;
}

static int teardown(void **state)
{
  int ret = fake_teardown(state);   /* Stops the app, if a test failed */

  free(g_d);
  return ret;
}

/****************************************************************************
 * Name: test_messages_whole
 *
 * Description:
 *   A message read whole (the owner's decision, 2026-12): the Editor's
 *   read-only mode, titled by the peer, its text in pages; Space turns
 *   it.
 ****************************************************************************/

static void test_messages_whole(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_whole },
    { 900, img_whole },
    { 950, page_on },
    { 1900, img_whole_2 },
    { 1950, NULL },
  };

  assert_int_equal(strlen(SATURDAY), 562);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_written, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_messages_inbox
 *
 * Description:
 *   The inbox: the conversations, the newest first, two of them unread,
 *   one of each kind of name (a number, an SMS sender's, a channel's, a
 *   node's id); the next page; a conversation's options; deleting asks
 *   first.
 ****************************************************************************/

static void test_messages_inbox(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, start_app },
    { 500, img_inbox },
    { 550, options },
    { 800, img_inbox_options },
    { 850, letter_x },
    { 1200, img_inbox_delete },
    { 1250, NULL },
  };

  static const struct step_s pages[] =
  {
    { 20, start_app },
    { 500, page_on },
    { 800, img_inbox_2 },
    { 850, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_d->nconvs, COUNT(g_talks));
  assert_int_equal(g_d->subject, 1);
  msgapp_init(g_d);
  run(pages, 4);
}

/****************************************************************************
 * Name: test_messages_inbox_none
 *
 * Description:
 *   The inbox with no conversation, and while they cannot be read.
 ****************************************************************************/

static void test_messages_inbox_none(void **state)
{
  static const struct step_s empty[] =
  {
    { 20, start_app },
    { 500, img_inbox_empty },
    { 550, NULL },
  };

  static const struct step_s refused[] =
  {
    { 20, start_app },
    { 500, img_inbox_unread },
    { 550, NULL },
  };

  g_ntalks = 0;
  run(empty, 3);
  msgapp_init(g_d);
  g_refuses = true;
  run(refused, 3);
  assert_true(g_d->unreadable);
}

/****************************************************************************
 * Name: test_messages_thread
 *
 * Description:
 *   A thread: an SMS's, its newest unread, the reply typed and counted, and
 *   refused; one whose last message failed, others sent, delivered and
 *   still going, the options of that one, and deleting it, which asks; a
 *   channel's, with who sent each; and one whose network was removed, only
 *   to read.
 ****************************************************************************/

static void test_messages_thread(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, start_app },
    { 500, enter },
    { 900, img_thread },
    { 950, type_reply },              /* Echoed 0.5 s on, then counted */
    { 1700, type_more },
    { 1750, img_thread_typed },
    { 1800, enter },
    { 2150, img_thread_refused },
    { 2200, NULL },
  };

  static const struct step_s failed[] =
  {
    { 20, start_app },
    { 500, open_rowan },
    { 900, img_thread_failed },
    { 950, bubble_up },
    { 1000, options },
    { 1200, img_thread_options },
    { 1250, letter_x },
    { 1600, img_thread_delete },
    { 1650, NULL },
  };

  static const struct step_s channel[] =
  {
    { 20, start_app },
    { 500, open_hut },
    { 900, img_thread_channel },
    { 950, NULL },
  };

  static const struct step_s removed[] =
  {
    { 20, start_app },
    { 500, open_gone },
    { 900, img_thread_removed },
    { 950, NULL },
  };

  run(steps, 9);
  assert_int_equal(g_d->thread.id, 1);
  assert_string_equal(g_d->draft, "On my way, ten minutes");
  msgapp_init(g_d);
  run(failed, 9);
  assert_int_equal(g_d->subject, 2000 + COUNT(g_rowan));
  msgapp_init(g_d);
  run(channel, 4);
  assert_int_equal(g_d->thread.id, 3);
  msgapp_init(g_d);
  run(removed, 4);
  assert_int_equal(g_d->thread.id, 7);
  assert_true(g_d->thread.read_only);
}

/****************************************************************************
 * Name: test_messages_thread_long
 *
 * Description:
 *   A thread with more messages than are kept on the screen: its newest,
 *   one of them cut; then, up through six pages, the older ones, the
 *   newest dropped for them.
 ****************************************************************************/

static void test_messages_thread_long(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, start_app },
    { 500, open_long },
    { 900, img_thread_long },
    { 950, bubble_up },
    { 1000, climb },
    { 1200, climb },
    { 1400, climb },
    { 1600, climb },
    { 1800, climb },
    { 2100, img_thread_older },
    { 2150, NULL },
  };

  run(steps, 11);
  assert_int_equal(g_d->thread.id, 5);
  assert_int_equal(g_d->nseen, MSGAPP_KEPT);
  assert_true(g_d->newer);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_messages_whole, setup, teardown),
    cmocka_unit_test_setup_teardown(test_messages_inbox, setup_app,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_messages_inbox_none, setup_app,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_messages_thread, setup_app,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_messages_thread_long, setup_app,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_messages", tests, NULL, NULL);
}
