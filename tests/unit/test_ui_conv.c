/****************************************************************************
 * pnut-os/tests/unit/test_ui_conv.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's Conversation (RFC 0037, the canvas's Cat-Conversation): its
 * bubbles, the composer and its typed text, older bubbles a page at a
 * time, options on a bubble.  A fake app and a fake Service states on one
 * loop with the ui module, drawing into a frame in memory.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "apptpl.h"
#include "blocks.h"
#include "icons.h"
#include "keymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define THREAD      7
#define OPT_DELETE  1
#define OPT_CALL    2

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_conv[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

/* What a step saw, kept while the loop runs */

static char g_top[16];
static char g_title[64];
static bool g_typing;
static int g_from;
static int g_count;               /* Bubbles loaded */
static int g_focus;               /* The bubble focused, or -1 */
static uint32_t g_ids[TPL_CONV_KEPT];
static char g_draft[481];
static char g_mark[8];            /* The newest bubble's mark's glyph */
static bool g_in_view;            /* The bubble focused is on screen */
static int32_t g_frame_x[2];      /* The first two bubbles' frames, */
static int32_t g_frame_x2[2];     /* ... left and right on screen */
static char g_given[481];         /* The composer's text a Show gives */
static int g_painted;             /* Bubbles drawn focused (inverted) */
static int g_painted_at;          /* ... the last of them, or -1 */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void bubble(FAR pnut_ui_bubble_t *b, uint32_t id, bool out,
                   FAR const char *text, int minutes, int mark)
{
  memset(b, 0, sizeof(*b));
  b->id = id;
  b->out = out;
  strlcpy(b->text, text, sizeof(b->text));
  b->at = g_now - minutes * 60;
  strcpy(b->icon, "messages");
  b->mark = mark;
}

/* Ola's thread, as Cat-Conversation draws it, on SMS */

static void show_thread(bool more)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_conversation_t *c = &in.content.conversation;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  strcpy(in.title, "Ola");
  strcpy(in.middle, "Send");
  in.options_count = 2;
  in.options[0].id = OPT_DELETE;
  strcpy(in.options[0].label, "Delete message");
  strcpy(in.options[0].letter, "x");
  in.options[1].id = OPT_CALL;
  strcpy(in.options[1].label, "Call");
  strcpy(in.options[1].letter, "c");
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  c->bubbles_count = 4;
  bubble(&c->bubbles[0], 1, false, "Are we still on for Thursday?", 15,
         PNUT_UI_BUBBLE_MARK_NONE);
  bubble(&c->bubbles[1], 2, true, "Yes, 18:00 at the station", 12,
         PNUT_UI_BUBBLE_MARK_DELIVERED);
  bubble(&c->bubbles[2], 3, false, "No signal here, on the mesh", 9,
         PNUT_UI_BUBBLE_MARK_NONE);
  bubble(&c->bubbles[3], 4, true, "OK, see you there", 5,
         PNUT_UI_BUBBLE_MARK_SENDING);
  c->more = more;
  c->has_field = true;
  strcpy(c->field.placeholder, "Message");
  strcpy(c->field.via, "SMS");
  strcpy(c->field.via_icon, "messages");
  c->field.live = true;
  strlcpy(c->field.text, g_given, sizeof(c->field.text));
  app_send_show(&g_app, &in);
}

static void show(void)
{
  show_thread(false);
}

static void show_more(void)
{
  show_thread(true);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 16);
}

static void look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR struct app_scr_s *st;
  int i;

  strlcpy(g_top, s->cls->name, sizeof(g_top));
  g_typing = s->typing;
  if (s->header != NULL)
    {
      strlcpy(g_title, block_header_text(s->header, BLOCK_HEADER_TITLE),
              sizeof(g_title));
    }

  if (strcmp(g_top, "app") == 0)
    {
      st = s->state;
      g_count = st->t.conv.count;
      g_focus = st->t.conv.focus;
      for (i = 0; i < g_count; i++)
        {
          g_ids[i] = st->t.conv.ids[i];
        }

      strlcpy(g_draft, st->t.conv.field.text, sizeof(g_draft));
      g_painted = 0;
      g_painted_at = -1;
      for (i = 0; i < g_count; i++)
        {
          lv_obj_t *frame = lv_obj_get_child(st->t.conv.items[i],
                                             st->t.conv.froms & (1u << i) ?
                                             1 : 0);

          if (lv_obj_get_style_bg_opa(frame, 0) == LV_OPA_COVER)
            {
              g_painted++;
              g_painted_at = i;
            }
        }

      if (g_focus >= 0)
        {
          lv_area_t f;
          lv_area_t b;

          lv_obj_get_coords(st->t.conv.items[g_focus], &f);
          lv_obj_get_coords(st->t.conv.box, &b);
          g_in_view = f.y1 >= b.y1 && f.y2 <= b.y2;
        }

      for (i = 0; i < 2 && i < g_count; i++)
        {
          lv_area_t area;

          lv_obj_get_coords(lv_obj_get_child(st->t.conv.items[i], 0),
                            &area);
          g_frame_x[i]  = area.x1;
          g_frame_x2[i] = area.x2;
        }

      if (g_count > 0)
        {
          lv_obj_t *meta = lv_obj_get_child(st->t.conv.items[g_count - 1],
                                            -1);

          strlcpy(g_mark, lv_label_get_text(lv_obj_get_child(meta, -1)),
                  sizeof(g_mark));
        }
    }
}

static void mark(void)
{
  g_from = g_app.nevents;
}

static void type(FAR const char *text)
{
  for (; *text != '\0'; text++)
    {
      key((unsigned char)*text, false);
    }
}

/* Find held and a steering letter: steering while typing */

static void steer(uint32_t letter)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key(letter, false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

static int setup(void **state)
{
  fake_setup(state);
  g_top[0] = '\0';
  g_title[0] = '\0';
  g_typing = false;
  g_from = 0;
  g_count = 0;
  g_focus = -2;
  g_draft[0] = '\0';
  g_given[0] = '\0';
  write_manifest(FAKE_NOTES, "messages", 2, g_conv);
  return 0;
}

static int teardown(void **state)
{
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_conv_shown
 *
 * Description:
 *   The thread: bubbles in and out, the newest at the foot, the composer
 *   focused for typing (Cat-Conversation).
 ****************************************************************************/

static void img_shown(void)
{
  save("app-conversation");
}

static void test_conv_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, look },
    { 310, img_shown },
    { 400, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_top, "app");
  assert_string_equal(g_title, "Ola");
  assert_int_equal(g_count, 4);
  assert_int_equal(g_focus, -1);          /* The composer */
  assert_true(g_typing);

  /* Others' at the left, the owner's at the right (8 px in) */

  assert_int_equal(g_frame_x[0], 8);
  assert_int_equal(g_frame_x2[1], 240 - 8 - 1);
}

/****************************************************************************
 * Name: test_conv_days
 *
 * Description:
 *   When each message was: today its clock, on one of the six days before
 *   its weekday too, earlier its date.
 ****************************************************************************/

static char g_whens[4][16];

static void show_days(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_conversation_t *c = &in.content.conversation;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  strcpy(in.title, "Ola");
  strcpy(in.middle, "Send");
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  c->bubbles_count = 4;
  bubble(&c->bubbles[0], 1, false, "The hut opens on Friday",
         7 * 24 * 60 + 15, PNUT_UI_BUBBLE_MARK_NONE);
  bubble(&c->bubbles[1], 2, true, "I have the keys", 6 * 24 * 60 + 5,
         PNUT_UI_BUBBLE_MARK_DELIVERED);
  bubble(&c->bubbles[2], 3, false, "Are we still on for Thursday?",
         20 * 60, PNUT_UI_BUBBLE_MARK_NONE);
  bubble(&c->bubbles[3], 4, true, "Yes, 18:00 at the station", 12,
         PNUT_UI_BUBBLE_MARK_DELIVERED);
  c->has_field = true;
  strcpy(c->field.placeholder, "Message");
  strcpy(c->field.via, "SMS");
  strcpy(c->field.via_icon, "messages");
  app_send_show(&g_app, &in);
}

static void whens_look(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;
  FAR lv_obj_t *meta;
  int i;

  for (i = 0; i < 4; i++)
    {
      /* The line under it: the network's icon, the time, the mark */

      meta = lv_obj_get_child(st->t.conv.items[i], -1);
      strlcpy(g_whens[i], lv_label_get_text(lv_obj_get_child(meta, 1)),
              sizeof(g_whens[i]));
    }
}

static void days_look(void)
{
  whens_look();
  save("app-conversation-days");
}

static void test_conv_days(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_days },
    { 300, days_look },
    { 400, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_whens[0], "15 Sep 13:52");
  assert_string_equal(g_whens[1], "Wed 14:02");
  assert_string_equal(g_whens[2], "Mon 18:07");
  assert_string_equal(g_whens[3], "13:55");
}

/****************************************************************************
 * Name: test_conv_new_year
 *
 * Description:
 *   ... on New Year's day: a day of the year that ended by its date and its
 *   clock, one more than twelve months ago by its date and its year.
 ****************************************************************************/

#define NEW_YEAR  1798808820      /* Fri 1 Jan 2027, 14:07 in Warsaw */

static void show_new_year(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_conversation_t *c = &in.content.conversation;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  strcpy(in.title, "Ola");
  strcpy(in.middle, "Send");
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  c->bubbles_count = 4;
  bubble(&c->bubbles[0], 1, false, "The hut is closed this week",
         371 * 24 * 60, PNUT_UI_BUBBLE_MARK_NONE);
  bubble(&c->bubbles[1], 2, true, "Is the hut open this year?",
         7 * 24 * 60 + 5, PNUT_UI_BUBBLE_MARK_DELIVERED);
  bubble(&c->bubbles[2], 3, false, "Yes, until Sunday", 15 * 60,
         PNUT_UI_BUBBLE_MARK_NONE);
  bubble(&c->bubbles[3], 4, true, "Happy new year!", 12,
         PNUT_UI_BUBBLE_MARK_DELIVERED);
  c->has_field = true;
  strcpy(c->field.placeholder, "Message");
  strcpy(c->field.via, "SMS");
  strcpy(c->field.via_icon, "messages");
  app_send_show(&g_app, &in);
}

static void new_year_look(void)
{
  whens_look();
  save("app-conversation-new-year");
}

static int new_year(void **state)
{
  g_now = NEW_YEAR;
  return setup(state);
}

static int new_year_over(void **state)
{
  g_now = FAKE_NOW;
  return teardown(state);
}

static void test_conv_new_year(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_new_year },
    { 300, new_year_look },
    { 400, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_whens[0], "26 Dec 2025");
  assert_string_equal(g_whens[1], "25 Dec 14:02");
  assert_string_equal(g_whens[2], "Thu 23:07");
  assert_string_equal(g_whens[3], "13:55");
}

/****************************************************************************
 * Name: test_conv_send
 *
 * Description:
 *   Text typed goes into the composer; Enter submits it to the app; the app
 *   clears the draft; the middle softkey on an empty composer submits
 *   nothing.
 ****************************************************************************/

static void type_reply(void)
{
  type("See you th");
}

static void hint(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
  strcpy(in.change.hint, "10/160");
  app_send_update(&g_app, &in);
}

static void img_typing(void)
{
  save("app-conversation-typing");
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void clear_draft(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_change = PNUT_UI_UPDATE_REQUEST_DRAFT_TAG;
  app_send_update(&g_app, &in);
}

static void soft_middle(void)
{
  key(KEYMAP_F2, true);
}

static void test_conv_send(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, mark },
    { 310, type_reply },
    { 400, hint },
    { 500, img_typing },
    { 510, enter },
    { 600, clear_draft },
    { 700, look },
    { 710, soft_middle },
    { 800, NULL },
  };

  FAR const pnut_ui_text_t *t;

  run(steps, 12);
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 1);
  assert_int_equal(t->screen, THREAD);
  assert_string_equal(t->text, "See you th");
  assert_true(t->submitted);
  assert_string_equal(g_draft, "");
}

/****************************************************************************
 * Name: test_conv_live
 *
 * Description:
 *   A live composer echoes its text as typed, at most every 0.5 s, never
 *   at every key.
 ****************************************************************************/

static void type_abc(void)
{
  type("abc");
}

static void type_d(void)
{
  type("d");
}

static void test_conv_live(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, mark },
    { 310, type_abc },
    { 1000, type_d },
    { 1700, NULL },
  };

  FAR const pnut_ui_text_t *t;
  int n;

  run(steps, 7);
  n = app_texts(&g_app, g_from, true, &t);
  assert_true(n >= 2 && n <= 3);
  assert_string_equal(t->text, "abcd");
  assert_false(t->submitted);             /* An echo */
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 0);
}

/****************************************************************************
 * Name: test_conv_echo_drops
 *
 * Description:
 *   An echo that takes its app off (its events wait, HOST_EVENTS of them)
 *   leaves no timer on the screen that went: none fires on it after.
 ****************************************************************************/

static FAR void *g_screen;        /* The thread, while it was on top */
static int g_waiting;             /* Events waiting before the echo */
static int g_ended;               /* ... and the app's end then */
static bool g_armed;              /* A timer armed on the screen gone */

static void open_two(void)
{
  app_open(&g_app, NULL, 2);
}

/* Enter, sending the draft, until the app's events wait, as many as the
 * host keeps
 */

static void fill(void)
{
  FAR struct host_app_s *app = host_app(&g_ui.host);
  int i;

  for (i = 0; i < 2 * HOST_EVENTS && app->count < HOST_EVENTS; i++)
    {
      enter();
    }

  g_screen  = ui_top(&g_ui);
  g_waiting = app->count;
  g_ended   = g_app.ended;
  type("e");                      /* Echoed 0.5 s on: one too many */
}

static void armed_look(void)
{
  FAR struct pnut_timer_s *timer;

  g_armed = false;
  for (timer = g_loop->armed; timer != NULL; timer = timer->next)
    {
      g_armed |= timer->arg == g_screen;
    }
}

static void test_conv_echo_drops(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_two },
    { 200, show },
    { 300, fill },
    { 1050, armed_look },         /* The echo was due at 800 */
    { 1900, NULL },
  };

  strcpy(g_given, "See you th");
  run(steps, 6);
  assert_int_equal(g_waiting, HOST_EVENTS);
  assert_int_equal(g_ended, -1);
  assert_int_equal(g_app.ended, PNUT_STATUS_BUSY);
  assert_false(g_armed);
}

/****************************************************************************
 * Name: test_conv_older
 *
 * Description:
 *   Find and W leave the composer for the newest bubble; W climbs; past
 *   the oldest, with more, the older page is asked once; it comes above,
 *   the focus kept; Options name the bubble focused; S back down to the
 *   composer.
 ****************************************************************************/

static void steer_up(void)
{
  steer('w');
}

static void up4(void)
{
  int i;

  for (i = 0; i < 4; i++)
    {
      key('w', false);
    }
}

static void up(void)
{
  key('w', false);
}

static void older(void)
{
  static pnut_ui_bubbles_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.first = 4;
  in.bubbles_count = 2;
  bubble(&in.bubbles[0], 11, false, "Lunch tomorrow?", 60 * 24, 0);
  bubble(&in.bubbles[1], 12, true, "Sure", 60 * 24 - 5,
         PNUT_UI_BUBBLE_MARK_DELIVERED);
  app_send_bubbles(&g_app, &in);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void option_delete(void)
{
  key('x', false);
}

static void down5(void)
{
  int i;

  for (i = 0; i < 5; i++)
    {
      key('s', false);
    }
}

static int g_count_before;
static int g_focus_before;

static bool g_in_view_before;
static bool g_typing_before;

static void look_before(void)
{
  look();
  g_count_before = g_count;
  g_focus_before = g_focus;
  g_in_view_before = g_in_view;
  g_typing_before = g_typing;
}

static void test_conv_older(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_more },
    { 300, mark },
    { 310, steer_up },
    { 320, up4 },                         /* To the oldest, and past it */
    { 400, up },                          /* Asked already: not again */
    { 450, look_before },
    { 500, older },
    { 600, up },
    { 650, options },
    { 700, option_delete },
    { 800, down5 },                       /* Four bubbles, the composer */
    { 900, look },
    { 1000, NULL },
  };

  FAR const pnut_ui_input_t *in;
  int n = 0;
  int i;

  run(steps, 15);
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_PAGE_TAG)
        {
          assert_int_equal(g_app.events[i].kind.page.screen, THREAD);
          assert_int_equal(g_app.events[i].kind.page.first, 4);
          n++;
        }
    }

  assert_int_equal(n, 1);
  assert_int_equal(g_count_before, 4);
  assert_int_equal(g_focus_before, 0);    /* The oldest */
  assert_true(g_in_view_before);
  assert_int_equal(g_count, 6);
  assert_int_equal(g_ids[0], 11);
  assert_int_equal(g_ids[2], 1);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->row, 12);          /* Up from Ola's first: "Sure" */
  assert_int_equal(in->option, OPT_DELETE);
  assert_int_equal(g_focus, -1);
  assert_true(g_typing);
}

/****************************************************************************
 * Name: test_conv_open
 *
 * Description:
 *   Enter or E on a bubble opens it: the app is told its id (row opened),
 *   and the bubble stays focused; the middle softkey, the composer's, does
 *   nothing on a bubble; Enter in the composer still submits.
 ****************************************************************************/

static void key_e(void)
{
  key('e', false);
}

static void down3(void)
{
  int i;

  for (i = 0; i < 3; i++)
    {
      key('s', false);
    }
}

static void test_conv_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, mark },
    { 310, steer_up },                    /* The newest bubble: 4 */
    { 320, up },                          /* 3 */
    { 330, enter },
    { 340, soft_middle },
    { 400, look_before },
    { 410, up },                          /* 2 */
    { 420, key_e },
    { 500, down3 },                       /* 3, 4, the composer */
    { 510, type_reply },
    { 520, enter },
    { 600, look },
    { 700, NULL },
  };

  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_text_t *t;
  int i;

  run(steps, 16);
  assert_int_equal(g_focus_before, 2);    /* Still on it */
  assert_false(g_typing_before);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 2);
  assert_int_equal(in->screen, THREAD);
  assert_int_equal(in->row, 2);
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          g_app.events[i].kind.input.action ==
          PNUT_UI_INPUT_ACTION_ROW_OPENED)
        {
          assert_int_equal(g_app.events[i].kind.input.row, 3);
          break;
        }
    }

  /* Only the two bubbles opened, and the text submitted from the
   * composer: the middle softkey sent nothing
   */

  assert_int_equal(app_texts(&g_app, g_from, false, &t), 1);
  assert_string_equal(t->text, "See you th");
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_INPUT_TAG)
        {
          assert_int_equal(g_app.events[i].kind.input.action,
                           PNUT_UI_INPUT_ACTION_ROW_OPENED);
        }
    }

  assert_int_equal(g_focus, -1);
  assert_true(g_typing);
}

/****************************************************************************
 * Name: test_conv_updates
 *
 * Description:
 *   Updates: a new bubble, the newest; a bubble's mark; a bubble taken
 *   off; the hint; a draft set by the app.
 ****************************************************************************/

static void update_bubble(uint32_t id, int mark)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
  bubble(&in.change.bubble, id, true, "On my way", 0, mark);
  app_send_update(&g_app, &in);
}

static void new_bubble(void)
{
  update_bubble(9, PNUT_UI_BUBBLE_MARK_SENDING);
}

static void mark_sent(void)
{
  update_bubble(9, PNUT_UI_BUBBLE_MARK_FAILED);
}

static void remove_first(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_change = PNUT_UI_UPDATE_REQUEST_REMOVED_TAG;
  in.change.removed = 1;
  app_send_update(&g_app, &in);
}

static void set_draft(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_change = PNUT_UI_UPDATE_REQUEST_DRAFT_TAG;
  strcpy(in.change.draft, "Sp\xc3\xb3\xc5\xba" "ni\xc4\x99 si\xc4\x99");
  app_send_update(&g_app, &in);
}

static void img_updated(void)
{
  save("app-conversation-updated");
}

static void test_conv_updates(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, new_bubble },
    { 400, mark_sent },
    { 500, remove_first },
    { 600, hint },
    { 700, set_draft },
    { 800, look },
    { 810, img_updated },
    { 900, NULL },
  };

  run(steps, 11);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_count, 4);
  assert_int_equal(g_ids[0], 2);
  assert_int_equal(g_ids[3], 9);
  assert_string_equal(g_mark, UI_ICON_ALERT);
  assert_string_equal(g_draft, "Sp\xc3\xb3\xc5\xba" "ni\xc4\x99 si\xc4\x99");
}

/****************************************************************************
 * Name: test_conv_focus_replaced
 *
 * Description:
 *   The bubble focused, replaced by an Update (its mark changed, or the
 *   app sending its newest again), keeps the focus, drawn focused, and
 *   Options still name it: never its neighbour.  For a bubble in the
 *   middle, the newest, and with all four sent again in order.
 ****************************************************************************/

static void replace_third(void)
{
  update_bubble(3, PNUT_UI_BUBBLE_MARK_DELIVERED);
}

static void replace_newest(void)
{
  update_bubble(4, PNUT_UI_BUBBLE_MARK_DELIVERED);
}

static void replace_all(void)
{
  update_bubble(1, PNUT_UI_BUBBLE_MARK_NONE);
  update_bubble(2, PNUT_UI_BUBBLE_MARK_DELIVERED);
  update_bubble(3, PNUT_UI_BUBBLE_MARK_NONE);
  update_bubble(4, PNUT_UI_BUBBLE_MARK_DELIVERED);
}

static void delete_focused(void)
{
  mark();
  options();
  option_delete();
}

static void focus_check(uint32_t id)
{
  FAR const pnut_ui_input_t *in;

  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_count, 4);
  assert_true(g_focus >= 0);
  assert_int_equal(g_ids[g_focus], id);
  assert_int_equal(g_painted, 1);
  assert_int_equal(g_painted_at, g_focus);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->row, id);
}

static void test_conv_focus_replaced(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, steer_up },                    /* The newest, id 4 */
    { 310, up },                          /* Id 3 */
    { 400, replace_third },
    { 500, look },
    { 510, delete_focused },
    { 600, NULL },
  };

  run(steps, 9);
  focus_check(3);
}

static void test_conv_focus_replaced_newest(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, steer_up },                    /* The newest, id 4 */
    { 400, replace_newest },
    { 500, look },
    { 510, delete_focused },
    { 600, NULL },
  };

  run(steps, 8);
  focus_check(4);
}

static void up2(void)
{
  key('w', false);
  key('w', false);
}

static void test_conv_focus_replaced_all(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, steer_up },                    /* The newest, id 4 */
    { 310, up2 },                         /* Id 2 */
    { 400, replace_all },
    { 500, look },
    { 510, delete_focused },
    { 600, NULL },
  };

  run(steps, 9);
  focus_check(2);
}

/****************************************************************************
 * Name: test_conv_window
 *
 * Description:
 *   The thread holds 30 bubbles and scrolls on (the owner's decision):
 *   older pages keep coming, and the newest are dropped for them, not the
 *   page; the focus stays on the bubble the owner was on.  While the
 *   newest are gone a new bubble is not added, and S past the newest held
 *   asks the app for them once (Page, newer), staying there: the composer
 *   comes with the thread shown again, which holds its newest anew.
 ****************************************************************************/

static int g_pages;

/* W from where the focus is to the oldest, and past it: the page asked */

static void climb(void)
{
  int i;

  look();
  for (i = 0; i < g_count; i++)
    {
      key('w', false);
    }
}

/* The page asked: six older bubbles, from the bubbles held */

static void answer_page(void)
{
  static pnut_ui_bubbles_request_t in;
  int j;

  look();
  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.first = g_count;
  in.bubbles_count = 6;
  for (j = 0; j < 6; j++)
    {
      bubble(&in.bubbles[j], 100 * (g_pages + 1) + j, j % 2 == 1, "Older",
             60 * (g_pages + 2) - j, 0);
    }

  in.more = true;
  app_send_bubbles(&g_app, &in);
  g_pages++;
}

static void down_all(void)
{
  int i;

  for (i = 0; i < 32; i++)
    {
      key('s', false);
    }
}

/* The window as it was before the thread is shown again */

static uint32_t g_win_ids[4];
static int g_win_count;
static int g_win_focus;
static bool g_win_typing;
static int g_win_painted;
static int g_win_painted_at;

static void keep_window(void)
{
  look();
  g_win_count = g_count;
  g_win_ids[0] = g_ids[0];
  g_win_ids[1] = g_ids[5];
  g_win_ids[2] = g_ids[6];
  g_win_ids[3] = g_ids[29];
  g_win_focus = g_focus;
  g_win_typing = g_typing;
  g_win_painted = g_painted;
  g_win_painted_at = g_painted_at;
}

static void test_conv_window(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_more },
    { 300, mark },
    { 310, steer_up },
    { 400, climb },
    { 460, answer_page },                 /* 10 held */
    { 520, climb },
    { 580, answer_page },                 /* 16 */
    { 640, climb },
    { 700, answer_page },                 /* 22 */
    { 760, climb },
    { 820, answer_page },                 /* 28 */
    { 880, climb },
    { 940, answer_page },                 /* 30: ids 1 to 4 dropped */
    { 1000, climb },
    { 1060, answer_page },                /* Ids 100 to 105 dropped */
    { 1120, new_bubble },                 /* Newer: not added */
    { 1180, down_all },
    { 1240, keep_window },
    { 1300, show },                       /* The app's answer */
    { 1400, look },
    { 1500, NULL },
  };

  int asked = 0;
  int newer = 0;
  int i;

  g_pages = 0;
  run(steps, 23);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_PAGE_TAG)
        {
          if (g_app.events[i].kind.page.newer)
            {
              newer++;
            }
          else
            {
              assert_int_equal(g_app.events[i].kind.page.first,
                               asked < 5 ? 4 + 6 * asked : 30);
              asked++;
            }
        }
    }

  assert_int_equal(asked, 6);             /* Each page asked, once */
  assert_int_equal(g_win_count, 30);
  assert_int_equal(g_win_ids[0], 600);    /* The last page's oldest */
  assert_int_equal(g_win_ids[1], 605);
  assert_int_equal(g_win_ids[2], 500);
  assert_int_equal(g_win_ids[3], 205);    /* The newest held */
  assert_int_equal(newer, 1);             /* Asked once */
  assert_int_equal(g_win_focus, 29);      /* Not the composer */
  assert_false(g_win_typing);
  assert_int_equal(g_win_painted, 1);
  assert_int_equal(g_win_painted_at, 29);

  /* Shown again: its newest, the composer focused for typing */

  assert_int_equal(g_count, 4);
  assert_int_equal(g_ids[3], 4);
  assert_int_equal(g_focus, -1);
  assert_true(g_typing);
}

/* A page that comes from elsewhere (a bubble came meanwhile) is dropped,
 * and W asks again from the bubbles held now
 */

static void test_conv_page_dropped(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_more },
    { 300, mark },
    { 310, steer_up },
    { 320, up4 },                         /* To the oldest, and past it */
    { 400, new_bubble },                  /* 5 held */
    { 500, older },                       /* From 4: dropped */
    { 600, up },                          /* Asked again */
    { 700, look },
    { 800, NULL },
  };

  int first[2];
  int n = 0;
  int i;

  run(steps, 11);
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_PAGE_TAG)
        {
          assert_true(n < 2);
          first[n++] = g_app.events[i].kind.page.first;
        }
    }

  assert_int_equal(n, 2);
  assert_int_equal(first[0], 4);
  assert_int_equal(first[1], 5);
  assert_int_equal(g_count, 5);
  assert_int_equal(g_ids[0], 1);
}

/* An empty page answers the page asked (the app could not read it now):
 * with more, W asks again; without, the thread begins there and W asks
 * no more
 */

static void no_page(bool more)
{
  static pnut_ui_bubbles_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.first = 4;
  in.more = more;
  app_send_bubbles(&g_app, &in);
}

static void no_page_yet(void)
{
  no_page(true);
}

static void no_page_left(void)
{
  no_page(false);
}

static void test_conv_page_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_more },
    { 300, mark },
    { 310, steer_up },
    { 320, up4 },                         /* To the oldest, and past it */
    { 400, no_page_yet },
    { 500, up },                          /* Asked again */
    { 600, no_page_left },
    { 700, up },                          /* None left: not asked */
    { 800, look },
    { 900, NULL },
  };

  int n = 0;
  int i;

  run(steps, 12);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_PAGE_TAG)
        {
          assert_int_equal(g_app.events[i].kind.page.first, 4);
          assert_false(g_app.events[i].kind.page.newer);
          n++;
        }
    }

  assert_int_equal(n, 2);
  assert_int_equal(g_count, 4);
  assert_int_equal(g_focus, 0);           /* Still on the oldest */
}

/****************************************************************************
 * Name: test_conv_draft_given
 *
 * Description:
 *   The thread shown again with the reply the app kept (R54): the
 *   composer holds it, and what is typed next goes on after it.
 ****************************************************************************/

static void show_given(void)
{
  look();
  assert_string_equal(g_draft, "");
  strcpy(g_given, "See you th");
  show();
}

static void type_rest(void)
{
  look();
  assert_string_equal(g_draft, "See you th");
  mark();
  type("ere");
}

static void test_conv_draft_given(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, show_given },
    { 400, type_rest },
    { 1000, look },
    { 1100, NULL },
  };

  FAR const pnut_ui_text_t *t;

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_draft, "See you there");
  assert_true(app_texts(&g_app, g_from, true, &t) >= 1);
  assert_string_equal(t->text, "See you there");
}

/****************************************************************************
 * Name: test_conv_invalid
 *
 * Description:
 *   Two bubbles of one id: invalid.  Older bubbles for another screen, or
 *   from a place not asked, are dropped.
 ****************************************************************************/

static int g_status1;

static void show_twice(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  in.content.conversation.bubbles_count = 2;
  bubble(&in.content.conversation.bubbles[0], 5, false, "a", 2, 0);
  bubble(&in.content.conversation.bubbles[1], 5, false, "b", 1, 0);
  app_send_show(&g_app, &in);
}

static void keep_status(void)
{
  g_status1 = g_app.status;
}

static void older_elsewhere(void)
{
  static pnut_ui_bubbles_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD + 1;
  in.first = 4;
  in.bubbles_count = 1;
  bubble(&in.bubbles[0], 21, false, "x", 99, 0);
  app_send_bubbles(&g_app, &in);
}

static void older_unasked(void)
{
  static pnut_ui_bubbles_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.first = 3;
  in.bubbles_count = 1;
  bubble(&in.bubbles[0], 22, false, "y", 99, 0);
  app_send_bubbles(&g_app, &in);
}

static void test_conv_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_twice },
    { 300, keep_status },
    { 310, show_more },
    { 400, older_elsewhere },
    { 500, older_unasked },
    { 600, look },
    { 700, NULL },
  };

  run(steps, 9);
  assert_int_equal(g_status1, PNUT_STATUS_INVALID);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_count, 4);
}

/****************************************************************************
 * Name: test_conv_packs
 *
 * Description:
 *   The thread with the UI started in DINish Condensed, then ttyp0: the
 *   bubbles in the pack's text, at the sides as in Pnut Pixel.
 ****************************************************************************/

static bool g_pack_used;          /* The pack in use as the thread drew */

static void img_pack(void)
{
  char name[32];

  g_pack_used = strcmp(g_theme_pack->id, g_pack) == 0;
  snprintf(name, sizeof(name), "%s-conversation", g_pack);
  save(name);
}

static void test_conv_packs(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, look },
    { 310, img_pack },
    { 400, NULL },
  };

  static FAR const char * const packs[2] =
  {
    "dinish", "ttyp0"
  };

  int i;

  for (i = 0; i < 2; i++)
    {
      g_pack = packs[i];
      g_pack_used = false;
      run(steps, 6);
      assert_true(g_pack_used);
      assert_int_equal(g_count, 4);
      assert_int_equal(g_frame_x[0], 8);
      assert_int_equal(g_frame_x2[1], 240 - 8 - 1);
    }

  theme_pack_use(0);
}

/****************************************************************************
 * Name: test_conv_sheet
 *
 * Description:
 *   A sheet over the thread takes the keys the composer had: a letter types
 *   nothing, though a message comes meanwhile, and Enter confirms.  Closed,
 *   the composer has them again, and its draft.
 ****************************************************************************/

static bool g_seen[4];

static void sheet_type(void)
{
  key('h', false);
}

static void sheet_show(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD + 1;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "Delete the message?");
  app_send_show(&g_app, &in);
}

static void sheet_message(void)
{
  static pnut_ui_update_request_t in;

  g_seen[0] = !ui_top(&g_ui)->typing;
  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  in.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
  bubble(&in.change.bubble, 9, false, "Still there?", 0,
         PNUT_UI_BUBBLE_MARK_NONE);
  app_send_update(&g_app, &in);
}

static void sheet_enter(void)
{
  g_seen[1] = !ui_top(&g_ui)->typing;
  key('x', false);
  key(KEYMAP_ENTER, true);
}

/* A letter that steers where nothing is typed */

static void sheet_again(void)
{
  key('a', false);
}

static void sheet_look(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[2] = app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_CONFIRMED,
                         &in) == 1 && in->screen == THREAD + 1;
  g_seen[3] = strcmp(((FAR struct app_scr_s *)
                      ui_top(&g_ui)->state)->t.conv.draft, "ha") == 0 &&
              ui_top(&g_ui)->typing;
}

static void test_conv_sheet(void **state)
{
  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
    PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
  };

  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, sheet_type },
    { 340, sheet_show },
    { 440, sheet_message },
    { 540, sheet_enter },
    { 600, sheet_again },
    { 640, sheet_look },
    { 700, NULL },
  };

  int i;

  write_manifest(FAKE_NOTES, "messages", 2, templates);
  run(steps, 10);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_conv_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_days, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_new_year, new_year,
                                    new_year_over),
    cmocka_unit_test_setup_teardown(test_conv_send, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_live, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_echo_drops, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_conv_older, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_open, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_updates, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_focus_replaced, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_conv_focus_replaced_newest, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_conv_focus_replaced_all, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_conv_window, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_page_dropped, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_conv_page_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_draft_given, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_conv_invalid, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_packs, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_sheet, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_conv", tests, NULL, NULL);
}
