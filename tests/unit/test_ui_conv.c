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
  b->at = FAKE_NOW - minutes * 60;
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
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 0);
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

static void look_before(void)
{
  look();
  g_count_before = g_count;
  g_focus_before = g_focus;
  g_in_view_before = g_in_view;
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
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_conv_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_send, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_live, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_older, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_updates, setup, teardown),
    cmocka_unit_test_setup_teardown(test_conv_invalid, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_conv", tests, NULL, NULL);
}
