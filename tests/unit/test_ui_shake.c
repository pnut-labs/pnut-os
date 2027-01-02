/****************************************************************************
 * pnut-os/tests/unit/test_ui_shake.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The screen that asks the owner to shake the phone for a new key
 * (scr_shake.c, RFC 0039; Ui.Shake, RFC 0037), with a fake app, a fake
 * Motion, which says what the test tells it to, and a fake Haptics: drawn
 * again once, at half; one buzz at the end, none after Cancel or Skip;
 * nothing taken but Back while the phone moves, nor beneath the screen
 * until the glass shows that; Skip after a time in a row without movement;
 * under a call, the SIM PIN and the centre; each of Motion's refusals, and
 * both ways its stream ends; an app that goes; only after a person's own
 * key, and soon after it; a page of the system UI's own that asks; a build
 * without the shake, where nothing of it shows.  The approved pictures, and
 * those of the other keys, in English, Polish and French, go to
 * SCREENS_DIR.  The names are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <libintl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include <pnut/language.h>

#include "fake_app.h"

#include "pnut/haptics.pnut.h"
#include "pnut/motion.pnut.h"
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"
#include "pnut/telephony.pnut.h"

#include "app.h"
#include "apps.h"
#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NODE          5           /* The app's screen, "My node" */
#define OTHER         "org.example.mail"

#define IDENTITY      PNUT_UI_SHAKE_FOR_UI_SHAKE_MESH_IDENTITY
#define A_KEY         PNUT_UI_SHAKE_FOR_UI_SHAKE_KEY
#define PASSWORD      PNUT_UI_SHAKE_FOR_UI_SHAKE_PASSWORD

#define CANCELLED     PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED
#define DONE          PNUT_UI_SHAKE_END_UI_SHAKE_DONE
#define SKIPPED       PNUT_UI_SHAKE_END_UI_SHAKE_SKIPPED
#define NOT_SHOWN     PNUT_UI_SHAKE_END_UI_SHAKE_NOT_SHOWN

/* The softkeys' centres, and the header's title */

#define MIDDLE_X      120
#define RIGHT_X       200
#define KEYS_Y        (320 - 16)
#define TITLE_X       100
#define TITLE_Y       28

#define STILL         1000        /* Skip after so long, in these tests */
#define PRESS         1000        /* A press counts so long, in those of it */

/* A refresh takes so long, in these tests; and something new takes keys and
 * taps so long after it is drawn, at the latest: the refresh running, its
 * own, UI_ARMED_MS, and 100 ms for a slow computer
 */

#define GLASS         100
#define SEEN          (2 * GLASS + UI_ARMED_MS + 100)

#define STEPS(s)      s, sizeof(s) / sizeof(s[0])

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What the fake Motion answers a Shake */

enum answer_e
{
  OPENS = 0,
  NOT_ABLE,
  CANNOT_TELL,                    /* UNAVAILABLE, without a code */
  BUSY,
  REFUSED,                        /* No permission */
  SILENT,                         /* Never answered */
  ENDS                            /* Opens, and is over at once */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct pnut_motion_server_s g_motion;
static bool g_motion_up;
static bool g_no_motion;          /* No Motion from the start */

/* What it answers the first Shakes; OPENS after them */

static enum answer_e g_answers[8];
static int g_shakes;
static struct pnut_stream_s g_stream;
static int g_closed;              /* Streams the system UI gave up */

static struct pnut_haptics_server_s g_haptics;
static int g_buzzes;
static int g_buzz_effect;
static int g_buzz_use;
static bool g_no_buzz_answer;     /* Haptics takes it and says nothing */

/* What the app was answered */

static int g_replies;
static int g_reply;
static uint32_t g_reply_code;
static bool g_coming;
static int g_end;

static int g_marked;              /* g_updates at a step */
static FAR const char *g_lang;    /* The run's language, or NULL */
static int g_key;                 /* What the app asks the shake for */
static bool g_page_changes_mind;  /* A page takes back what it asked */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The fake Motion */

static void motion_closed(FAR struct pnut_stream_s *stream, int status,
                          FAR void *arg)
{
  g_closed++;
}

static void motion_shake(FAR struct pnut_motion_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_motion_shake_request_t *in,
                         FAR void *arg)
{
  int n = g_shakes++;

  switch (n < 8 ? g_answers[n] : OPENS)
    {
      case ENDS:
      case OPENS:
        assert_false(g_stream.open);      /* One at a time */
        memset(&g_stream, 0, sizeof(g_stream));
        assert_int_equal(pnut_motion_shake_accept(server, req, &g_stream,
                                                  NULL, motion_closed,
                                                  NULL), 0);
        if (n < 8 && g_answers[n] == ENDS)
          {
            pnut_stream_end(&g_stream, PNUT_STATUS_ENDED);
          }

        break;

      case NOT_ABLE:
        pnut_motion_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                         PNUT_MOTION_ERROR_CODE_NOT_ABLE,
                         "no accelerometer");
        break;

      case CANNOT_TELL:
        pnut_motion_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                         PNUT_MOTION_ERROR_CODE_NONE,
                         "who calls cannot be told now");
        break;

      case BUSY:
        pnut_motion_fail(server, req, PNUT_STATUS_BUSY,
                         PNUT_MOTION_ERROR_CODE_BUSY, "shaken already");
        break;

      case REFUSED:
        pnut_motion_fail(server, req, PNUT_STATUS_DENIED,
                         PNUT_MOTION_ERROR_CODE_NONE,
                         "for the system UI alone");
        break;

      default:
        break;
    }
}

static const struct pnut_motion_handlers_s g_motion_handlers =
{
  .shake = motion_shake,
};

static void motion_up(void)
{
  assert_int_equal(pnut_motion_serve(g_loop, "motion", 0,
                                     &g_motion_handlers, NULL, &g_motion),
                   0);
  g_motion_up = true;
}

static void motion_down(void)
{
  pnut_motion_close(&g_motion);
  memset(&g_stream, 0, sizeof(g_stream));
  g_motion_up = false;
}

/* What it says: the movement in this stream, how long it is still */

static void motion_says(uint32_t moved, uint32_t still)
{
  pnut_motion_shaking_t item;

  assert_true(g_stream.open);
  memset(&item, 0, sizeof(item));
  item.moved_ms = moved;
  item.still_ms = still;
  assert_int_equal(pnut_motion_shake_push(&g_motion, &g_stream, &item), 0);
}

/* The fake Haptics */

static void haptics_effect(FAR struct pnut_haptics_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_haptics_effect_request_t *in,
                           FAR void *arg)
{
  pnut_haptics_reply_t out;

  g_buzzes++;
  g_buzz_effect = in->effect;
  g_buzz_use    = in->use;
  if (g_no_buzz_answer)
    {
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_haptics_effect_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_haptics_handlers_s g_haptics_handlers =
{
  .effect = haptics_effect,
};

static void fakes_before(FAR struct pnut_loop_s *loop)
{
  if (!g_no_motion)
    {
      motion_up();
    }

  assert_int_equal(pnut_haptics_serve(loop, "haptics", 0,
                                      &g_haptics_handlers, NULL,
                                      &g_haptics), 0);
}

static void fakes_after(void)
{
  if (g_motion_up)
    {
      motion_down();
    }

  pnut_haptics_close(&g_haptics);
}

/* The app: "My node", whose middle softkey is Replace */

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, FAKE_NOTES, 32);
}

static void show_node(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = NODE;
  strcpy(in.title, "My node");
  strcpy(in.middle, "Replace");
  in.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strcpy(in.content.empty.heading, "M-7F3A");
  strcpy(in.content.empty.text, "Your name on the mesh.");
  app_send_show(&g_app, &in);
}

/* The owner's own key: the app is told MIDDLE, by hand */

static void press(void)
{
  key(KEYMAP_ENTER, true);
}

static void answered(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_shake_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  g_replies++;
  g_reply      = status;
  g_reply_code = err != NULL ? err->code : 0;
  g_coming     = out != NULL && out->coming;
  g_end        = out != NULL ? (int)out->end : -1;
}

static void ask_for(int what)
{
  pnut_ui_shake_request_t in;

  memset(&in, 0, sizeof(in));
  in.key = what;
  assert_int_equal(pnut_ui_shake(&g_app.client, &in, 4000, answered, NULL),
                   0);
}

static void ask(void)
{
  ask_for(g_key);
}

/* The app's Shaken events, the last one's end (-1: none) */

static int shaken(FAR int *end)
{
  int n = 0;
  int i;

  *end = -1;
  for (i = 0; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_SHAKEN_TAG)
        {
          *end = g_app.events[i].kind.shaken.end;
          n++;
        }
    }

  return n;
}

/* The last event of a kind among the app's, or -1 */

static int last_of(pb_size_t kind)
{
  int i;

  for (i = g_app.nevents - 1; i >= 0; i--)
    {
      if (g_app.events[i].which_kind == kind)
        {
          return i;
        }
    }

  return -1;
}

static void mark(void)
{
  g_marked = g_updates;
}

/* The shake's screen as it is drawn: its steps lit, its words, its middle
 * softkey's (NULL: none)
 */

static FAR struct tpl_busy_s *parts(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  assert_ptr_equal(s->cls, &g_scr_shake);
  return s->state;
}

static int lit(void)
{
  FAR struct tpl_busy_s *b = parts();
  int n = 0;
  int i;

  for (i = 0; i < TPL_BUSY_STEPS; i++)
    {
      n += lv_obj_get_style_bg_opa(b->steps[i], 0) == LV_OPA_COVER;
    }

  return n;
}

static FAR const char *line(void)
{
  return lv_label_get_text(parts()->text);
}

/* Why the phone is shaken: the label above the bar */

static FAR const char *why(void)
{
  FAR lv_obj_t *bar = parts()->bar;

  return lv_label_get_text(lv_obj_get_child(lv_obj_get_parent(bar),
                                            lv_obj_get_index(bar) - 1));
}

static bool skip_there(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR lv_obj_t *keys = lv_obj_get_child(s->root, -1);

  return lv_obj_get_child_count(block_softkey(keys, 1)) > 0;
}

/* Whether the shake's screen is anywhere on the stack */

static bool on_stack(void)
{
  int i;

  for (i = 0; i < g_ui.depth; i++)
    {
      if (g_ui.stack[i]->cls == &g_scr_shake)
        {
          return true;
        }
    }

  return false;
}

/* None of the shake's timers runs on */

static void no_timers(void)
{
  assert_null(g_ui.shake.wait);
  assert_null(g_ui.shake.again);
  assert_null(g_ui.shake.quiet_timer);
}

/* Alt+N: the centre, elsewhere */

static void alt_n(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key('n', false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

/* The slot holding the pack of lang, chosen; none for NULL */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  g_lang = lang;
  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  unlink(CONFIG_LIBC_LOCALE_PATH "/pl");  /* Links, made here */
  unlink(CONFIG_LIBC_LOCALE_PATH "/fr");
  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, NULL), 0);
  if (lang != NULL)
    {
      snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
      snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
      assert_int_equal(symlink(pack, path), 0);
      assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, lang),
                       0);
    }

  pnut_language_apply(CONFIG_LIBC_LOCALE_PATH);
  textdomain(UI_DOMAIN);
}

static int setup(void **state)
{
  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
  };

  fake_setup(state);
  g_before = fakes_before;
  g_after  = fakes_after;
  g_still  = STILL;
  g_glass  = GLASS;
  write_manifest(FAKE_NOTES, "messages", 1, templates);
  memset(g_answers, 0, sizeof(g_answers));
  memset(&g_stream, 0, sizeof(g_stream));
  g_no_motion   = false;
  g_no_buzz_answer = false;
  g_shakes      = 0;
  g_closed      = 0;
  g_buzzes      = 0;
  g_buzz_effect = -1;
  g_buzz_use    = -1;
  g_replies     = 0;
  g_reply       = -1;
  g_coming      = false;
  g_end         = -1;
  g_key         = IDENTITY;
  g_page_changes_mind = false;
  slot(NULL);
  return 0;
}

static int teardown(void **state)
{
  return fake_teardown(state);
}

/* The way to the shake: the app open, its own screen up, the owner's Enter,
 * and the app's Shake as it is told.  Its screen is drawn by 900.
 */

#define TO_THE_SHAKE \
  { 10, connect_app }, \
  { 40, open_app }, \
  { 80, show_node }, \
  { 300, press }, \
  { 320, ask }

/* Ways on from there */

static void still_now(void)
{
  motion_says(0, 500);
}

static void press_back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

/****************************************************************************
 * Name: test_shake_done
 *
 * Description:
 *   The app's Shake is answered at once: its screen comes, drawn in one
 *   refresh with the key that asked, and the app is told Hidden.  Motion
 *   says something four times a second: the glass is drawn again once, at
 *   half, with five of the ten steps lit.  At five seconds one buzz, an
 *   outcome's, Shaken before Shown, and one refresh with the app's screen.
 ****************************************************************************/

static void before_press(void)
{
  mark();
  press();
}

static void done_up(void)
{
  int end;

  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_true(g_coming);
  assert_int_equal(shaken(&end), 0);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 1);
  assert_int_equal(g_updates, g_marked + 1);
  assert_int_equal(lit(), 0);
  assert_string_equal(block_header_text(ui_top(&g_ui)->header,
                                        BLOCK_HEADER_TITLE), "New identity");
  assert_string_equal(lv_label_get_text(parts()->heading),
                      "Shake the phone");
  assert_string_equal(line(), "A few seconds are enough.");
  assert_false(skip_there());
  mark();
}

static void done_250(void)
{
  motion_says(250, 0);
}

static void done_1000(void)
{
  motion_says(1000, 0);
}

static void done_2499(void)
{
  motion_says(2499, 0);
}

static void done_not_half(void)
{
  assert_int_equal(g_updates, g_marked);
  assert_int_equal(lit(), 0);
  motion_says(2500, 0);
}

static void done_half(void)
{
  assert_int_equal(g_updates, g_marked + 1);
  assert_int_equal(lit(), 5);
  assert_string_equal(line(), "Half done. Keep shaking.");
  assert_false(skip_there());
  mark();
}

static void done_3000(void)
{
  motion_says(3000, 0);
}

static void done_paused(void)
{
  motion_says(3000, 750);
}

static void done_4999(void)
{
  motion_says(4999, 0);
}

static void done_not_yet(void)
{
  assert_int_equal(g_updates, g_marked);
  assert_int_equal(lit(), 5);
  assert_int_equal(g_buzzes, 0);
  motion_says(5001, 0);
}

static void done_over(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, DONE);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 1);
  assert_true(last_of(PNUT_UI_EVENT_SHAKEN_TAG) <
              last_of(PNUT_UI_EVENT_SHOWN_TAG));
  assert_int_equal(g_buzzes, 1);
  assert_int_equal(g_buzz_effect,
                   PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_SUCCESS);
  assert_int_equal(g_buzz_use, PNUT_HAPTICS_USE_HAPTICS_USE_NOTIFICATION);
  assert_int_equal(g_closed, 1);  /* Motion let go of */
  assert_false(g_stream.open);
  assert_int_equal(g_shakes, 1);
  no_timers();
  show_node();                    /* Shown answered: the same screen */
}

static void done_drawn(void)
{
  assert_int_equal(g_updates, g_marked + 1);
  assert_false(g_ui.shake.haptics_open);
  assert_int_equal(g_replies, 1);
}

static void test_shake_done(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, before_press },
    { 320, ask },
    { 1000, done_up },
    { 1020, done_250 },
    { 1080, done_1000 },
    { 1140, done_2499 },
    { 1300, done_not_half },
    { 1500, done_half },
    { 1520, done_3000 },
    { 1580, done_paused },
    { 1640, done_4999 },
    { 1700, done_not_yet },
    { 1800, done_over },
    { 2000, done_drawn },
    { 2020, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_unseen
 *
 * Description:
 *   The shake over by itself, done or its sensor failed: the hand is still
 *   shaking and the glass still shows the shake, so that a tap or a key
 *   does nothing on the app's screen until it is seen.  After that they are
 *   the app's again.
 ****************************************************************************/

static int g_inputs;              /* The app's inputs before */

static void unseen_done(void)
{
  g_inputs = app_events_of(&g_app, PNUT_UI_EVENT_INPUT_TAG);
  motion_says(5000, 0);
}

static void unseen_failing(void)
{
  g_inputs = app_events_of(&g_app, PNUT_UI_EVENT_INPUT_TAG);
  pnut_stream_end(&g_stream, PNUT_STATUS_UNAVAILABLE);
}

static void unseen_all(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(shaken(&end), 1);
  tap(MIDDLE_X, KEYS_Y);
  tap(TITLE_X, TITLE_Y);
  press();
  key(KEYMAP_F2, true);
  press_back();
  alt_n();
}

static void unseen_nothing(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_INPUT_TAG),
                   g_inputs);
  ask();
}

static void unseen_refused(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  tap(MIDDLE_X, KEYS_Y);
}

static void unseen_seen(void)
{
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_INPUT_TAG),
                   g_inputs + 1);
}

static void test_shake_unseen(void **state)
{
  static const struct step_s done[] =
  {
    TO_THE_SHAKE,
    { 900, unseen_done },
    { 930, unseen_all },
    { 1100, unseen_nothing },
    { 1200 + SEEN, unseen_refused },
    { 1300 + SEEN, unseen_seen },
    { 1320 + SEEN, NULL },
  };

  static const struct step_s fails[] =
  {
    TO_THE_SHAKE,
    { 900, unseen_failing },
    { 1500, unseen_all },
    { 1650, unseen_nothing },
    { 1750 + SEEN, unseen_refused },
    { 1850 + SEEN, unseen_seen },
    { 1870 + SEEN, NULL },
  };

  run(STEPS(done));

  teardown(state);
  setup(state);
  g_answers[1] = NOT_ABLE;
  run(STEPS(fails));
}

/****************************************************************************
 * Name: test_shake_pictures
 *
 * Description:
 *   The approved pictures (asked, half, still) in English, Polish and
 *   French, and the same screen for a new key and a new password, each with
 *   its own sentence: every line within its room, the last one above the
 *   softkeys.
 ****************************************************************************/

static void picture(FAR const char *what)
{
  static const char * const keys[] =
  {
    "", "", "-key", "-password"
  };

  static const char * const whys[] =
  {
    NULL, UI_T_SHAKE_WHY_IDENTITY, UI_T_SHAKE_WHY_KEY,
    UI_T_SHAKE_WHY_PASSWORD
  };

  FAR lv_obj_t *text = parts()->text;
  char name[64];
  lv_area_t area;

  lv_obj_update_layout(ui_top(&g_ui)->root);
  lv_obj_get_coords(text, &area);
  assert_true(area.y2 < 320 - BLOCK_FOOTER_H - 6);
  assert_string_equal(why(), _(whys[g_key]));
  assert_string_equal(block_header_text(ui_top(&g_ui)->header,
                                        BLOCK_HEADER_TITLE_CUT),
                      block_header_text(ui_top(&g_ui)->header,
                                        BLOCK_HEADER_TITLE));

  /* Of another key, the first picture: the others differ in its sentence */

  if (g_key == IDENTITY || what[0] == '\0')
    {
      snprintf(name, sizeof(name), "%s%sshake%s%s",
               g_lang != NULL ? g_lang : "", g_lang != NULL ? "-" : "",
               keys[g_key], what);
      save(name);
    }
}

static void picture_asks(void)
{
  picture("");
}

static void picture_half(void)
{
  assert_int_equal(lit(), 5);
  picture("-half");
}

static void picture_still(void)
{
  assert_int_equal(lit(), 0);
  assert_true(skip_there());
  picture("-still");
}

static void half_now(void)
{
  motion_says(2600, 0);
}

static void test_shake_pictures(void **state)
{
  static const char * const langs[] =
  {
    NULL, "pl", "fr"
  };

  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, picture_asks },
    { 600 + STILL, picture_still },
    { 620 + STILL, half_now },
    { 700 + STILL, picture_half },
    { 720 + STILL, NULL },
  };

  int i;
  int k;

  for (i = 0; i < 3; i++)
    {
      for (k = IDENTITY; k <= PASSWORD; k++)
        {
          teardown(state);
          setup(state);
          slot(langs[i]);
          g_key = k;
          run(STEPS(steps));
        }
    }

  slot(NULL);
}

/****************************************************************************
 * Name: test_shake_words
 *
 * Description:
 *   What the screen says of a key is the system's: a new key's and a new
 *   password's titles and sentences, each its own; and Skip's word on the
 *   softkey is the one its line names, in each language.
 ****************************************************************************/

static void test_shake_words(void **state)
{
  assert_string_equal(UI_T_SHAKE_IDENTITY, "New identity");
  assert_string_equal(UI_T_SHAKE_KEY, "New key");
  assert_string_equal(UI_T_SHAKE_PASSWORD, "New password");
  assert_string_equal(UI_T_SHAKE_WHY_KEY, "Your new key is made now, and "
                                          "shaking makes it harder to "
                                          "guess.");
  assert_string_equal(UI_T_SHAKE_WHY_PASSWORD, "Your new password is made "
                                               "now, and shaking makes it "
                                               "harder to guess.");
  slot("pl");
  assert_string_equal(_(UI_T_SHAKE_KEY), "Nowy klucz");
  assert_string_equal(_(UI_T_SHAKE_PASSWORD), "Nowe has\xc5\x82o");
  assert_string_equal(UI_T_SHAKE_SKIP, "Pomi\xc5\x84");
  assert_non_null(strstr(UI_T_SHAKE_STILL, "Pomi\xc5\x84:"));
  slot("fr");
  assert_string_equal(_(UI_T_SHAKE_KEY), "Nouvelle cl\xc3\xa9");
  assert_string_equal(_(UI_T_SHAKE_PASSWORD), "Nouveau mot de passe");
  assert_string_equal(UI_T_SHAKE_SKIP, "Passer");
  assert_non_null(strstr(UI_T_SHAKE_STILL, "Passez"));
  slot(NULL);
  assert_false(scr_shake_known(-1));
  assert_false(scr_shake_known(0));
  assert_true(scr_shake_known(IDENTITY));
  assert_true(scr_shake_known(PASSWORD));
  assert_false(scr_shake_known(PASSWORD + 1));
  assert_int_equal(UI_SHAKE_STILL_MS, 10000);
  assert_int_equal(UI_TIME_PRESS, 10000);
}

/****************************************************************************
 * Name: test_shake_skip
 *
 * Description:
 *   Skip comes only after the time in a row without movement: a movement
 *   begins it anew.  Before it Enter does nothing, nor as it comes, before
 *   the glass shows it.  The first movement after takes it and its sentence
 *   away in one refresh, more movement draws nothing, and Enter does nothing
 *   until Skip is back, after the time without movement anew.  Then Enter is
 *   Skip.  Told SKIPPED, no buzz.
 ****************************************************************************/

static void skip_moves(void)
{
  motion_says(300, 0);
}

static void skip_not_yet(void)
{
  assert_false(skip_there());
  motion_says(300, 900);
}

static void skip_too_early(void)
{
  press();                        /* Nothing yet for Enter to do */
  key(KEYMAP_F2, true);
  tap(MIDDLE_X, KEYS_Y);
}

static void skip_unseen(void)
{
  assert_true(skip_there());
  skip_too_early();
}

static void skip_offered(void)
{
  int end;

  assert_true(skip_there());
  assert_int_equal(shaken(&end), 0);
  assert_int_equal(lit(), 0);
  assert_string_equal(line(), "No movement felt now. Can\xe2\x80\x99t shake "
                              "it? Skip: the phone can do it alone.");
  mark();
  motion_says(400, 0);
}

static void skip_moving(void)
{
  motion_says(600, 0);
  press();
  key(KEYMAP_F2, true);
  tap(MIDDLE_X, KEYS_Y);
}

static void skip_gone(void)
{
  int end;

  assert_int_equal(shaken(&end), 0);
  assert_false(skip_there());
  assert_int_equal(lit(), 0);
  assert_string_equal(line(), "A few seconds are enough.");
  assert_int_equal(g_updates, g_marked + 1);
  mark();
  motion_says(600, 600);
}

static void skip_still_gone(void)
{
  int end;

  assert_false(skip_there());
  skip_too_early();
  assert_int_equal(shaken(&end), 0);
}

static void skip_again(void)
{
  int end;

  assert_int_equal(shaken(&end), 0);
  assert_true(skip_there());
  assert_string_equal(line(), UI_T_SHAKE_STILL);
  assert_int_equal(g_updates, g_marked + 1);
}

static void skip_done(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, SKIPPED);
  assert_int_equal(g_buzzes, 0);
  assert_int_equal(g_closed, 1);
}

static void test_shake_skip(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 1100, skip_moves },
    { 1100 + STILL - 700, skip_not_yet },
    { 1100 + STILL - 600, skip_too_early },
    { 1100 + STILL + 60, skip_unseen },
    { 1100 + STILL + 60 + SEEN, skip_offered },
    { 1100 + STILL + 160 + SEEN, skip_moving },
    { 1100 + STILL + 360 + SEEN, skip_gone },
    { 1100 + 2 * STILL + SEEN, skip_still_gone },
    { 1100 + 2 * STILL + 2 * SEEN, skip_again },
    { 1100 + 2 * STILL + 3 * SEEN, press },
    { 1200 + 2 * STILL + 3 * SEEN, skip_done },
    { 1220 + 2 * STILL + 3 * SEEN, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_skip_tapped, test_shake_half_still
 *
 * Description:
 *   A tap on Skip is Skip, while Motion goes on saying that the phone is
 *   still.  Past half, the time without movement offers it
 *   under the bar at half and "Half done", never the sentence about no
 *   movement; half drawn takes a Skip offered before away, and so does a
 *   movement past half, the line still "Half done".
 ****************************************************************************/

static void skip_still(void)
{
  motion_says(0, STILL + SEEN);
}

static void tap_skip(void)
{
  assert_true(skip_there());
  tap(MIDDLE_X, KEYS_Y);
}

static void test_shake_skip_tapped(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, still_now },
    { 450 + STILL + SEEN, skip_still },
    { 500 + STILL + SEEN, tap_skip },
    { 600 + STILL + SEEN, skip_done },
    { 620 + STILL + SEEN, NULL },
  };

  run(STEPS(steps));
}

static void half_after_skip(void)
{
  assert_true(skip_there());
  motion_says(2600, 0);
}

static void half_no_skip(void)
{
  assert_int_equal(lit(), 5);
  assert_false(skip_there());
}

static void half_skip_again(void)
{
  assert_int_equal(lit(), 5);
  assert_true(skip_there());
  assert_string_equal(line(), "Half done. Keep shaking.");
  picture("-half-still");
}

static void half_more(void)
{
  mark();
  motion_says(2800, 0);
}

static void half_skip_gone(void)
{
  half_no_skip();
  assert_string_equal(line(), "Half done. Keep shaking.");
  assert_int_equal(g_updates, g_marked + 1);
}

static void test_shake_half_still(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 700 + STILL, half_after_skip },
    { 800 + STILL, half_no_skip },
    { 1000 + 2 * STILL, half_skip_again },
    { 1020 + 2 * STILL, half_more },
    { 1100 + 2 * STILL, half_skip_gone },
    { 1300 + 3 * STILL, half_skip_again },
    { 1300 + 3 * STILL + SEEN, press },
    { 1400 + 3 * STILL + SEEN, skip_done },
    { 1420 + 3 * STILL + SEEN, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_moving
 *
 * Description:
 *   While the phone moves, and before Motion's first word, touches do
 *   nothing: not on Cancel, nor on its function key, nor on the header,
 *   which opens the centre elsewhere, nor does Alt+N; nor a finger down as
 *   it moves and lifted once it is still.  Still, a tap on Cancel cancels.
 *   Told CANCELLED, no buzz.
 ****************************************************************************/

static void touch_all(void)
{
  tap(RIGHT_X, KEYS_Y);
  tap(MIDDLE_X, KEYS_Y);
  tap(TITLE_X, TITLE_Y);
  key(KEYMAP_F3, true);
  key(KEYMAP_F1, true);
  press();
  key('e', false);
  alt_n();
}

static void moving_first(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  touch_all();
}

static void moving_moves(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(shaken(&end), 0);
  motion_says(200, 0);
}

static void moving_thumb(void)
{
  touch_all();
  input_touch(&g_input, RIGHT_X, KEYS_Y, true);
}

static void moving_more(void)
{
  motion_says(400, 0);
}

static void moving_stopped(void)
{
  motion_says(400, 500);
}

static void moving_lifted(void)
{
  input_touch(&g_input, RIGHT_X, KEYS_Y, false);
}

static void moving_cancel(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(shaken(&end), 0);
  tap(RIGHT_X, KEYS_Y);
}

static void cancelled(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  assert_int_equal(g_buzzes, 0);
  assert_int_equal(g_closed, 1);
  assert_false(g_ui.shake.haptics_open);
  no_timers();
}

static void test_shake_moving(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 600, moving_first },
    { 700, moving_moves },
    { 740, moving_thumb },
    { 800, moving_more },
    { 860, moving_stopped },
    { 900, moving_lifted },
    { 960, moving_cancel },
    { 1060, cancelled },
    { 1080, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_back, test_shake_centre
 *
 * Description:
 *   Back cancels while the phone moves, too, and the page beneath takes
 *   keys at once, as after any screen left by a key; and Home leaves it as
 *   it leaves any screen.  Still, a tap on the header, or Alt+N, opens the
 *   centre as on any screen, over the shake, which goes on after it.
 *   Motion comes back under it: asked nothing until the shake is seen.
 ****************************************************************************/

static void home_down(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void home_up(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_home);
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void back_centre(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_notifs);
}

static void test_shake_back(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, moving_moves },
    { 960, press_back },
    { 1060, cancelled },
    { 1080, alt_n },
    { 1200, back_centre },
    { 1220, NULL },
  };

  static const struct step_s home[] =
  {
    TO_THE_SHAKE,
    { 900, moving_moves },
    { 960, home_down },
    { 2200, home_up },
    { 2220, NULL },
  };

  run(STEPS(steps));

  teardown(state);
  setup(state);
  run(STEPS(home));
}

/****************************************************************************
 * Name: test_shake_back_held
 *
 * Description:
 *   Back held on after it cancelled the shake: its repeats are no keys of
 *   the app's, so no press that brings the next shake either.  Let go and
 *   pressed again, it is one.
 ****************************************************************************/

static void held_down(void)
{
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void held_nothing(void)
{
  FAR const pnut_ui_input_t *last;

  cancelled();
  assert_int_equal(app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, &last),
                   0);
  ask();
}

static void held_let_go(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply, PNUT_STATUS_DENIED);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_int_equal(g_shakes, 1);
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  press_back();
}

static void held_pressed(void)
{
  FAR const pnut_ui_input_t *last;

  assert_int_equal(app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, &last),
                   1);
  assert_true(last->by_hand);
}

static void test_shake_back_held(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, held_down },
    { 1000, show_node },
    { 1000 + 2 * KEYMAP_DELAY_MS, held_nothing },
    { 1100 + 2 * KEYMAP_DELAY_MS, held_let_go },
    { 1200 + 2 * KEYMAP_DELAY_MS, held_pressed },
    { 1220 + 2 * KEYMAP_DELAY_MS, NULL },
  };

  run(STEPS(steps));
}

static void centre_open(void)
{
  tap(TITLE_X, TITLE_Y);
}

static void centre_over(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_notifs);
  assert_true(on_stack());
  assert_int_equal(g_closed, 1);
  press_back();
}

static void ends_ended(void)
{
  pnut_stream_end(&g_stream, PNUT_STATUS_UNAVAILABLE);
}

static void ends_back(void)
{
  motion_up();
}

static void centre_motion_gone(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_notifs);
  assert_int_equal(g_shakes, 1);
  no_timers();
  motion_down();
}

static void centre_not_asked(void)
{
  assert_true(g_ui.shake.connected);
  assert_int_equal(g_shakes, 1);
  press_back();
}

static void centre_gone(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(g_shakes, 2);
  assert_true(g_stream.open);
}

static void test_shake_centre(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, still_now },
    { 960, centre_open },
    { 1100, centre_over },
    { 1200, centre_gone },
    { 1220, NULL },
  };

  static const struct step_s motion[] =
  {
    TO_THE_SHAKE,
    { 900, still_now },
    { 960, ends_ended },
    { 1000, alt_n },
    { 1100, centre_motion_gone },
    { 1200, ends_back },
    { 3400, centre_not_asked },
    { 3600, centre_gone },
    { 3620, NULL },
  };

  run(STEPS(steps));

  teardown(state);
  setup(state);
  g_still = 60000;
  run(STEPS(motion));
}

/****************************************************************************
 * Name: test_shake_not_able, test_shake_denied, test_shake_no_motion
 *
 * Description:
 *   No motion sensor, or a broken one; a system UI without the permission;
 *   Motion not running at all: nothing shown, the app's screen never
 *   covered, and it is answered NOT_SHOWN.
 ****************************************************************************/

static void not_shown(void)
{
  int end;

  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_false(g_coming);
  assert_int_equal(g_end, NOT_SHOWN);
  assert_int_equal(shaken(&end), 0);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 0);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(g_updates, g_marked);
  assert_int_equal(g_buzzes, 0);
}

static void test_shake_not_able(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, before_press },
    { 320, ask },
    { 1000, not_shown },
    { 1020, NULL },
  };

  g_answers[0] = NOT_ABLE;
  run(STEPS(steps));
  assert_int_equal(g_shakes, 1);

  teardown(state);
  setup(state);
  g_answers[0] = REFUSED;
  run(STEPS(steps));
  assert_int_equal(g_shakes, 1);
}

static void test_shake_no_motion(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, before_press },
    { 320, ask },
    { 2800, not_shown },
    { 2820, NULL },
  };

  g_no_motion = true;
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_asked_again
 *
 * Description:
 *   Motion cannot tell who calls, then has another caller: the screen comes
 *   all the same, and it is asked again until it opens.  What it says then
 *   counts.  Cancelled before that, it is not asked again.
 ****************************************************************************/

static void again_shown(void)
{
  assert_true(g_coming);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(g_shakes, 1);
}

static void again_opened(void)
{
  assert_int_equal(g_shakes, 3);
  motion_says(2600, 0);
}

static void again_half(void)
{
  assert_int_equal(lit(), 5);
}

static void again_waits(void)
{
  assert_non_null(g_ui.shake.again);
  press_back();
}

static void again_not(void)
{
  int end;

  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  no_timers();
}

static void test_shake_asked_again(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 500, again_shown },
    { 1700, again_opened },
    { 1800, again_half },
    { 1820, NULL },
  };

  static const struct step_s cancel[] =
  {
    TO_THE_SHAKE,
    { 500, again_shown },
    { 520, again_waits },
    { 580, again_not },
    { 600, NULL },
  };

  g_answers[0] = CANNOT_TELL;
  g_answers[1] = BUSY;
  run(STEPS(steps));

  teardown(state);
  setup(state);
  g_answers[0] = BUSY;
  run(STEPS(cancel));
}

/****************************************************************************
 * Name: test_shake_silent
 *
 * Description:
 *   Motion that never answers: the screen comes without it.  Nothing says
 *   the phone moves, so that a touch is taken after a while, and Skip comes
 *   after its time.
 ****************************************************************************/

static void silent_not_yet(void)
{
  assert_int_equal(g_replies, 0);
  assert_false(on_stack());
}

static void silent_shown(void)
{
  assert_true(g_coming);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  tap(RIGHT_X, KEYS_Y);           /* It may move: not taken */
}

static void test_shake_silent(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 600, silent_not_yet },
    { 900, silent_shown },
    { 900 + STILL + SEEN, tap_skip },
    { 1000 + STILL + SEEN, skip_done },
    { 1020 + STILL + SEEN, NULL },
  };

  g_answers[0] = SILENT;
  g_closed = 1;                   /* No stream to close */
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_stream_ends
 *
 * Description:
 *   Motion ends its stream (the sensor failed, or it stopped), and its
 *   program goes and comes back: asked again each time, the movement
 *   before added to that of the new stream.
 ****************************************************************************/

static void ends_2000(void)
{
  motion_says(2000, 0);
}

static void ends_again(void)
{
  assert_int_equal(g_shakes, 2);
  assert_int_equal(lit(), 0);
  motion_says(400, 0);
}

static void ends_2400(void)
{
  assert_int_equal(lit(), 0);
  motion_down();
}

static void ends_third(void)
{
  assert_int_equal(g_shakes, 3);
  motion_says(200, 0);
}

static void ends_half(void)
{
  assert_int_equal(lit(), 5);
  motion_says(2700, 0);           /* 2000, 400 and 2700 */
}

static void ends_done(void)
{
  int end;

  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, DONE);
  assert_int_equal(g_buzzes, 1);
}

static void test_shake_stream_ends(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, ends_2000 },
    { 960, ends_ended },
    { 1600, ends_again },
    { 1660, ends_2400 },
    { 1760, ends_back },
    { 3600, ends_third },
    { 3700, ends_half },
    { 3800, ends_done },
    { 3820, NULL },
  };

  g_still = 60000;
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_time_over
 *
 * Description:
 *   Motion's time for one shake is over, the status ENDED: asked again at
 *   once, the movement before kept, and the time without any, so that Skip
 *   comes as if nothing was.  After a failure it waits half a second.
 ****************************************************************************/

static void over_ends(void)
{
  assert_int_equal(g_shakes, 1);
  pnut_stream_end(&g_stream, PNUT_STATUS_ENDED);
}

static void over_asked(void)
{
  assert_int_equal(g_shakes, 2);
  assert_true(g_stream.open);
  assert_null(g_ui.shake.again);
}

static void over_skip(void)
{
  assert_true(skip_there());
  assert_int_equal(g_shakes, 2);
  motion_says(600, 0);
}

static void over_half(void)
{
  assert_int_equal(lit(), 5);     /* 2000 and 600 */
  pnut_stream_end(&g_stream, PNUT_STATUS_UNAVAILABLE);
}

static void over_waits(void)
{
  assert_int_equal(g_shakes, 2);
  assert_non_null(g_ui.shake.again);
}

static void over_third(void)
{
  assert_int_equal(g_shakes, 3);
}

static void test_shake_time_over(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, ends_2000 },
    { 900 + STILL / 2, over_ends },
    { 1000 + STILL / 2, over_asked },
    { 1100 + STILL, over_skip },
    { 1200 + STILL, over_half },
    { 1300 + STILL, over_waits },
    { 2000 + STILL, over_third },
    { 2020 + STILL, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_new_stream
 *
 * Description:
 *   A stream's first words say neither movement nor none, as it has looked
 *   for less than half a second: what the one before said last holds on.
 *   So Skip, there as Motion's time was over, takes Enter at once; and a
 *   thumb on the glass of a phone that was moving does nothing yet.
 ****************************************************************************/

static void new_first_word(void)
{
  assert_int_equal(g_shakes, 2);
  motion_says(0, 0);
}

static void new_skip(void)
{
  assert_true(skip_there());
  press();
}

static void new_moving(void)
{
  motion_says(400, 0);
}

static void new_touched(void)
{
  tap(RIGHT_X, KEYS_Y);
}

static void new_not_taken(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(shaken(&end), 0);
  still_now();
}

static void test_shake_new_stream(void **state)
{
  static const struct step_s skip[] =
  {
    TO_THE_SHAKE,
    { 900, still_now },
    { 450 + STILL + SEEN, skip_still },
    { 500 + STILL + SEEN, over_ends },
    { 600 + STILL + SEEN, new_first_word },
    { 650 + STILL + SEEN, new_skip },
    { 750 + STILL + SEEN, skip_done },
    { 770 + STILL + SEEN, NULL },
  };

  static const struct step_s moving[] =
  {
    TO_THE_SHAKE,
    { 900, new_moving },
    { 950, over_ends },
    { 1050, new_first_word },
    { 1100, new_touched },
    { 1150, new_not_taken },
    { 1200, new_touched },
    { 1300, cancelled },
    { 1320, NULL },
  };

  run(STEPS(skip));

  teardown(state);
  setup(state);
  run(STEPS(moving));
}

/****************************************************************************
 * Name: test_shake_ends_each
 *
 * Description:
 *   A Motion that ends each stream as it opens, with ENDED too: asked again
 *   every half second, not at once.
 ****************************************************************************/

static void each_few(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_in_range(g_shakes, 3, 5);
}

static void test_shake_ends_each(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 2100, each_few },
    { 2120, NULL },
  };

  int i;

  for (i = 0; i < 8; i++)
    {
      g_answers[i] = ENDS;
    }

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_fails
 *
 * Description:
 *   The sensor fails with the screen up, and Motion then has none: the
 *   screen goes, and the app is told NOT_SHOWN: it makes its key.
 ****************************************************************************/

static void fails_told(void)
{
  int end;

  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, NOT_SHOWN);
  assert_int_equal(g_buzzes, 0);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
}

static void test_shake_fails(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, ends_2000 },
    { 960, ends_ended },
    { 1700, fails_told },
    { 1720, NULL },
  };

  g_answers[1] = NOT_ABLE;
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_call
 *
 * Description:
 *   A call over the shake: Motion's stream given up at once, and nothing
 *   asked while it rings, however long; no Skip counted meanwhile.  Once it
 *   went, the screen is there as it was, the movement kept, the time
 *   without any begun anew, and Motion asked again.
 ****************************************************************************/

static struct pnut_telephony_server_s g_tel_server;
static FAR struct pnut_publisher_s *g_call_topic;

static void tel_info(FAR struct pnut_telephony_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_telephony_call_info_request_t *in,
                     FAR void *arg)
{
  pnut_telephony_call_info_t out;

  memset(&out, 0, sizeof(out));
  out.id = 1;
  pnut_telephony_call_info_reply(server, req, PNUT_STATUS_OK, &out);
}

static void call_before(FAR struct pnut_loop_s *loop)
{
  static const struct pnut_telephony_handlers_s handlers =
  {
    .call_info = tel_info,
  };

  fakes_before(loop);
  assert_int_equal(pnut_telephony_call_advertise(loop, &g_call_topic), 0);
  assert_int_equal(pnut_telephony_serve(loop, "telephony", 0, &handlers,
                                        NULL, &g_tel_server), 0);
}

static void call_after(void)
{
  pnut_telephony_close(&g_tel_server);
  pnut_topic_unadvertise(g_call_topic);
  fakes_after();
}

static void call_tell(int state)
{
  pnut_telephony_call_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.id       = 1;
  msg.incoming = true;
  msg.began    = g_now;
  msg.state    = state;
  msg.reason   = PNUT_TELEPHONY_CALL_REASON_MISSED;
  assert_int_equal(pnut_telephony_call_publish(g_call_topic, &msg), 0);
}

static void call_rings(void)
{
  motion_says(2000, 0);
  call_tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void call_over(void)
{
  assert_true(ui_top(&g_ui)->cls->full);
  assert_true(on_stack());
  assert_int_equal(g_closed, 1);
  assert_int_equal(g_shakes, 1);
}

static void call_ends(void)
{
  assert_int_equal(g_shakes, 1);
  call_tell(PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void call_gone(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(shaken(&end), 0);
  assert_int_equal(g_shakes, 2);
  assert_int_equal(lit(), 0);
  assert_false(skip_there());
  motion_says(600, 0);
}

static void call_half(void)
{
  assert_int_equal(lit(), 5);     /* 2000 and 600 */
}

static void test_shake_call(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, call_rings },
    { 1600, call_over },
    { 1500 + STILL, call_ends },
    { 1900 + STILL, call_gone },
    { 2000 + STILL, call_half },
    { 2020 + STILL, NULL },
  };

  g_before = call_before;
  g_after  = call_after;
  g_call_service = "telephony";
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_under_call
 *
 * Description:
 *   A call rings between the owner's key and the app's Shake: the screen
 *   comes beneath it, and Motion is let go of until the owner sees it.
 ****************************************************************************/

static void under_rings(void)
{
  call_tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void under_there(void)
{
  assert_true(ui_top(&g_ui)->cls->full);
  assert_true(g_coming);
  assert_true(on_stack());
  assert_false(g_stream.open);
  assert_int_equal(g_shakes, 1);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 1);
  call_tell(PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void under_seen(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_true(g_stream.open);
  assert_int_equal(g_shakes, 2);
}

static void test_shake_under_call(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, press },
    { 320, under_rings },
    { 1000, ask },
    { 1300, under_there },
    { 1700, under_seen },
    { 1720, NULL },
  };

  g_before = call_before;
  g_after  = call_after;
  g_call_service = "telephony";
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_pin
 *
 * Description:
 *   The SIM PIN over the shake, as the lock would be: beneath it, the
 *   stream given up; then as it was, and asked again.
 ****************************************************************************/

static void pin_asked(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN);
}

static void pin_over(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_pin);
  assert_true(on_stack());
  assert_int_equal(g_closed, 1);
  key(KEYMAP_F3, true);           /* Skip, the SIM PIN's */
}

static void test_shake_pin(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, still_now },
    { 920, pin_asked },
    { 1100, pin_over },
    { 1300, centre_gone },
    { 1320, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_app_goes
 *
 * Description:
 *   The app crashes, or leaves, with the screen up: the screen goes with
 *   it, and Motion is let go of; with Motion still asked, nothing comes.
 *   Home takes both off, the app told CANCELLED behind; so does another
 *   app that comes.  The owner closes the app: told that, and to stop,
 *   never Shown.
 ****************************************************************************/

static void goes_crash(void)
{
  pnut_ui_disconnect(&g_app.client);
}

static void goes_leave(void)
{
  app_leave(&g_app);
}

static void goes_closed(void)
{
  host_close_app(host_app(&g_ui.host));
}

static void goes_gone(void)
{
  assert_false(on_stack());
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_home);
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
  assert_false(g_stream.open);
  assert_int_equal(g_buzzes, 0);
  no_timers();
}

static void goes_home(void)
{
  ui_home(&g_ui);
}

static void goes_told(void)
{
  int end;

  goes_gone();
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 0);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 1);
}

static void goes_stopped(void)
{
  int end;

  goes_gone();
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 0);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_STOP_TAG), 1);
}

static void goes_answered(void)
{
  goes_gone();
  assert_int_equal(g_replies, 1);
  assert_false(g_coming);
  assert_int_equal(g_end, CANCELLED);
}

static void goes_other(void)
{
  strcpy(g_named, OTHER);
  app_connect(&g_app2);
}

static void goes_other_opens(void)
{
  app_open(&g_app2, NULL, 8);
}

static void goes_replaced(void)
{
  int end;

  assert_int_equal(g_app2.opened, PNUT_STATUS_OK);
  assert_string_equal(host_app(&g_ui.host)->id, OTHER);
  assert_false(on_stack());
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 0);
  assert_false(g_stream.open);
}

/* A manifest gone: the id is no app's */

static void unlink_manifest(FAR const char *id)
{
  char path[160];

  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, id);
  assert_int_equal(unlink(path), 0);
}

static void test_shake_app_goes(void **state)
{
  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
  };

  static const struct step_s crash[] =
  {
    TO_THE_SHAKE,
    { 900, goes_crash },
    { 1100, goes_gone },
    { 1120, NULL },
  };

  static const struct step_s leave[] =
  {
    TO_THE_SHAKE,
    { 900, goes_leave },
    { 1100, goes_gone },
    { 1120, NULL },
  };

  static const struct step_s home[] =
  {
    TO_THE_SHAKE,
    { 900, goes_home },
    { 1100, goes_told },
    { 1120, NULL },
  };

  static const struct step_s closed[] =
  {
    TO_THE_SHAKE,
    { 900, goes_closed },
    { 1100, goes_stopped },
    { 1120, NULL },
  };

  static const struct step_s other[] =
  {
    TO_THE_SHAKE,
    { 900, goes_other },
    { 960, goes_other_opens },
    { 1100, goes_replaced },
    { 1120, NULL },
  };

  static const struct step_s asking[] =
  {
    TO_THE_SHAKE,
    { 400, goes_crash },
    { 1100, goes_gone },
    { 1120, NULL },
  };

  static const struct step_s behind[] =
  {
    TO_THE_SHAKE,
    { 400, goes_home },
    { 1100, goes_answered },
    { 1120, NULL },
  };

  run(STEPS(crash));
  assert_int_equal(g_closed, 1);

  teardown(state);
  setup(state);
  run(STEPS(leave));

  teardown(state);
  setup(state);
  run(STEPS(home));

  teardown(state);
  setup(state);
  run(STEPS(closed));

  teardown(state);
  setup(state);
  write_manifest(OTHER, "email", 1, templates);
  run(STEPS(other));

  /* A program from the developer's shell, which has no task to wait for */

  teardown(state);
  setup(state);
  g_who = WHO_SHELL;
  unlink_manifest(FAKE_NOTES);
  run(STEPS(crash));
  assert_int_equal(g_closed, 1);

  teardown(state);
  setup(state);
  g_answers[0] = SILENT;
  run(STEPS(asking));

  teardown(state);
  setup(state);
  g_answers[0] = SILENT;
  run(STEPS(behind));
}

/****************************************************************************
 * Name: test_shake_by_hand
 *
 * Description:
 *   Only after a person's own key or tap in the app: with none, or one from
 *   the developer's shell, a Shake is refused, DENIED with NOT_BY_HAND, and
 *   Motion is not asked.  One press brings one shake, and one more while
 *   Motion is asked brings none after.  A press before the app went behind
 *   brings none after, nor one before the shell's key.
 ****************************************************************************/

static void hand_refused(void)
{
  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply, PNUT_STATUS_DENIED);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_int_equal(g_shakes, 0);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  key_injected(KEYMAP_ENTER, true);
}

static void hand_shell(void)
{
  FAR const pnut_ui_input_t *last;

  assert_int_equal(app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_MIDDLE, &last),
                   1);
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_int_equal(g_shakes, 0);
  press();
}

static void hand_taken(void)
{
  assert_int_equal(g_replies, 3);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_true(g_coming);
  press_back();
}

static void hand_once(void)
{
  assert_int_equal(g_replies, 4);
  assert_int_equal(g_reply, PNUT_STATUS_DENIED);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  tap(MIDDLE_X, KEYS_Y);          /* A press, unused */
}

static void hand_back_again(void)
{
  assert_int_equal(host_start(&g_ui.host, FAKE_NOTES), 0);
}

static void hand_behind(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(g_replies, 5);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_int_equal(g_shakes, 1);
  tap(MIDDLE_X, KEYS_Y);
}

static void hand_tapped(void)
{
  assert_int_equal(g_replies, 6);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_true(g_coming);
}

static void hand_from_shell(void)
{
  key_injected(KEYMAP_ENTER, true);
}

static void hand_shells_last(void)
{
  FAR const pnut_ui_input_t *last;

  assert_int_equal(app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_MIDDLE, &last),
                   2);
  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
}

static void hand_twice(void)
{
  assert_int_equal(g_ui.shake.state, UI_SHAKE_ASKING);
  press();
}

static void hand_told_twice(void)
{
  FAR const pnut_ui_input_t *last;

  assert_int_equal(app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_MIDDLE, &last),
                   2);
  assert_int_equal(g_replies, 1);
  assert_true(g_coming);
  press_back();
}

static void hand_not_again(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply, PNUT_STATUS_DENIED);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_int_equal(g_shakes, 1);
}

static void test_shake_by_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 200, ask },
    { 300, hand_refused },
    { 320, ask },
    { 400, hand_shell },
    { 420, ask },
    { 1000, hand_taken },
    { 1100, ask },
    { 1200, hand_once },
    { 1300, goes_home },
    { 1500, hand_back_again },
    { 1600, show_node },
    { 1700, ask },
    { 1800, hand_behind },
    { 1820, ask },
    { 2400, hand_tapped },
    { 2420, NULL },
  };

  static const struct step_s then_shell[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 200, press },
    { 300, hand_from_shell },
    { 400, ask },
    { 500, hand_shells_last },
    { 520, NULL },
  };

  static const struct step_s twice[] =
  {
    TO_THE_SHAKE,
    { 400, hand_twice },
    { 900, hand_told_twice },
    { 1000, ask },
    { 1100, hand_not_again },
    { 1120, NULL },
  };

  run(STEPS(steps));

  teardown(state);
  setup(state);
  run(STEPS(then_shell));

  teardown(state);
  setup(state);
  g_answers[0] = SILENT;
  run(STEPS(twice));
}

/****************************************************************************
 * Name: test_shake_text_by_hand
 *
 * Description:
 *   A text submitted by a person's own key brings a shake too; the echo of
 *   what is typed next, sent from a timer with no key in hand, does not
 *   take that back.
 ****************************************************************************/

static void show_thread(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = NODE;
  strcpy(in.title, "Password");
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  in.content.conversation.has_field = true;
  in.content.conversation.field.max = 100;
  in.content.conversation.field.live = true;
  app_send_show(&g_app, &in);
}

static void text_types(void)
{
  key('a', false);
}

static void text_echoed(void)
{
  FAR const pnut_ui_text_t *last;

  assert_int_equal(app_texts(&g_app, 0, true, &last), 1);
  assert_false(last->by_hand);
  assert_int_equal(app_texts(&g_app, 0, false, &last), 0);
  ask();
}

static void text_refused(void)
{
  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  press();
}

static void text_submitted(void)
{
  FAR const pnut_ui_text_t *last;

  assert_int_equal(app_texts(&g_app, 0, false, &last), 1);
  assert_true(last->by_hand);
  key('b', false);
}

static void text_echoed_again(void)
{
  FAR const pnut_ui_text_t *last;

  assert_int_equal(app_texts(&g_app, 0, true, &last), 2);
  assert_false(last->by_hand);
  ask();
}

static void text_taken(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_true(g_coming);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
}

static void test_shake_text_by_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_thread },
    { 200, text_types },
    { 1500, text_echoed },
    { 1600, text_refused },
    { 1700, text_submitted },
    { 3000, text_echoed_again },
    { 3600, text_taken },
    { 3620, NULL },
  };

  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION
  };

  write_manifest(FAKE_NOTES, "messages", 1, templates);
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_press_old
 *
 * Description:
 *   A press counts for a time (10 s, a second here): a Shake later than
 *   that is refused as one without a press, and Motion is not asked; sooner
 *   it comes.  With the shake up a second one is BUSY, however long ago the
 *   press was.  A system UI told no time takes the default.
 ****************************************************************************/

static void old_refused(void)
{
  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply, PNUT_STATUS_DENIED);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_int_equal(g_shakes, 0);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  press();
}

static void old_taken(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_true(g_coming);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  ask();
}

static void old_busy(void)
{
  assert_int_equal(g_replies, 3);
  assert_int_equal(g_reply, PNUT_STATUS_BUSY);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
}

static void press_lasts(void)
{
  ui_times_default(&g_times);
  g_times.press = PRESS;
}

static void test_shake_press_old(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, press },
    { 400 + PRESS, ask },
    { 500 + PRESS, old_refused },
    { 200 + 2 * PRESS, ask },     /* 0.3 s before it is too old */
    { 800 + 2 * PRESS, old_taken },
    { 900 + 2 * PRESS, old_busy },
    { 920 + 2 * PRESS, NULL },
  };

  static const struct step_s none[] =
  {
    TO_THE_SHAKE,
    { 900, again_shown },
    { 920, NULL },
  };

  press_lasts();
  run(STEPS(steps));

  teardown(state);
  setup(state);
  press_lasts();
  g_times.press = 0;
  run(STEPS(none));
}

/****************************************************************************
 * Name: test_shake_press_covered
 *
 * Description:
 *   An app asks while a call covers it: the shake is coming, beneath the
 *   call, until the press is too old, and is then cancelled there, the app
 *   told so and its own screen back after the call.  At once when the press
 *   is too old as the screen would come, Motion slow to answer.  Seen once
 *   in time, it stays when it is covered again.  A page of the system UI's
 *   own gives no time, and its shake waits for the call's end.
 ****************************************************************************/

static void covered_waits(void)
{
  assert_true(ui_top(&g_ui)->cls->full);
  assert_true(g_coming);
  assert_true(on_stack());
}

static void covered_late(void)
{
  int end;

  assert_true(ui_top(&g_ui)->cls->full);
  assert_false(on_stack());
  assert_int_equal(g_replies, 1);
  assert_true(g_coming);
  assert_int_equal(shaken(&end), 1);
  assert_int_equal(end, CANCELLED);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 0);
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
  assert_int_equal(g_shakes, 1);
  assert_int_not_equal(g_buzz_effect,       /* The call's ring alone */
                       PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_SUCCESS);
  no_timers();
  call_tell(PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void covered_over(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 1);
  assert_int_equal(g_shakes, 1);
  ask();
}

static void covered_used(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
}

static void covered_again(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_pin);
  assert_true(on_stack());
  assert_int_equal(shaken(&end), 0);
  key(KEYMAP_F3, true);           /* Skip, the SIM PIN's */
}

static void covered_kept(void)
{
  int end;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(shaken(&end), 0);
  assert_int_equal(g_shakes, 3);
  assert_true(g_stream.open);
}

static void call_fakes(void)
{
  g_before = call_before;
  g_after  = call_after;
  g_call_service = "telephony";
}

static void test_shake_press_covered(void **state)
{
  static const struct step_s late[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, press },
    { 320, under_rings },
    { 400, ask },
    { 100 + PRESS, covered_waits },
    { 500 + PRESS, covered_late },
    { 900 + PRESS, covered_over },
    { 1000 + PRESS, covered_used },
    { 1020 + PRESS, NULL },
  };

  static const struct step_s slow[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, press },
    { 320, under_rings },
    { 100 + PRESS, ask },         /* Motion waited for past the time */
    { 800 + PRESS, covered_late },
    { 1200 + PRESS, covered_over },
    { 1220 + PRESS, NULL },
  };

  static const struct step_s seen[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, press },
    { 320, under_rings },
    { 400, ask },
    { 700, under_there },
    { 1000, under_seen },
    { 1020, pin_asked },
    { 800 + PRESS, covered_again },
    { 1000 + PRESS, covered_kept },
    { 1020 + PRESS, NULL },
  };

  press_lasts();
  call_fakes();
  run(STEPS(late));

  teardown(state);
  setup(state);
  press_lasts();
  call_fakes();
  g_answers[0] = SILENT;
  run(STEPS(slow));

  teardown(state);
  setup(state);
  press_lasts();
  call_fakes();
  run(STEPS(seen));
}

/****************************************************************************
 * Name: test_shake_refused
 *
 * Description:
 *   A key the list does not name, or none, is refused: INVALID, MALFORMED,
 *   and the press is left for one it names.  A second Shake while the first
 *   is being asked is BUSY.  One from an app behind is DENIED, NOT_OPEN.
 ****************************************************************************/

static void refuse_none(void)
{
  ask_for(0);
}

static void refuse_unknown(void)
{
  assert_int_equal(g_reply, PNUT_STATUS_INVALID);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_MALFORMED);
  g_reply = -1;
  ask_for(PASSWORD + 1);
}

static void refuse_known(void)
{
  assert_int_equal(g_replies, 2);
  assert_int_equal(g_reply, PNUT_STATUS_INVALID);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_MALFORMED);
  assert_int_equal(g_shakes, 0);
  ask_for(PASSWORD);
}

static void refuse_second(void)
{
  assert_int_equal(g_shakes, 1);
  ask();
}

static void refuse_busy(void)
{
  assert_int_equal(g_replies, 3);
  assert_int_equal(g_reply, PNUT_STATUS_BUSY);
}

static void refuse_first(void)
{
  assert_int_equal(g_replies, 4);
  assert_int_equal(g_reply, PNUT_STATUS_OK);
  assert_true(g_coming);
  assert_string_equal(block_header_text(ui_top(&g_ui)->header,
                                        BLOCK_HEADER_TITLE), "New password");
}

static void refuse_behind(void)
{
  assert_int_equal(g_replies, 5);
  assert_int_equal(g_reply, PNUT_STATUS_DENIED);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_OPEN);
}

static void test_shake_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 200, press },
    { 220, refuse_none },
    { 260, refuse_unknown },
    { 300, refuse_known },
    { 340, refuse_second },
    { 400, refuse_busy },
    { 900, refuse_first },
    { 920, goes_home },
    { 1000, ask },
    { 1100, refuse_behind },
    { 1120, NULL },
  };

  g_answers[0] = SILENT;
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_owed
 *
 * Description:
 *   The app answers the owner's Back with a Shake: that is its answer, and
 *   "Waiting for Notes" never comes over the shake.
 ****************************************************************************/

static void owed_quiet(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_null(app_opening_screen(&g_ui, NULL));
}

static void test_shake_owed(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, press_back },
    { 320, ask },
    { 1500, owed_quiet },
    { 1520, NULL },
  };

  ui_times_default(&g_times);
  g_times.busy = 600;
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_question
 *
 * Description:
 *   Another app's question about notifications waits for the shake's end:
 *   its sheet would ask for keys as the owner shakes.
 ****************************************************************************/

static struct pnut_notifications_server_s g_notifs;
static FAR struct pnut_publisher_s *g_notifs_info;
static uint32_t g_notifs_asking;

static void notifs_publish(void)
{
  static uint32_t version;
  pnut_notifications_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.version = ++version;
  msg.asking  = g_notifs_asking;
  msg.held    = g_notifs_asking;
  assert_int_equal(pnut_notifications_info_publish(g_notifs_info, &msg), 0);
}

static void notifs_list(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_page_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_page_t out;

  memset(&out, 0, sizeof(out));
  pnut_notifications_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notifs_typing(FAR struct pnut_notifications_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_notifications_typing_request_t *in,
                          FAR void *arg)
{
  pnut_notifications_reply_t out;

  memset(&out, 0, sizeof(out));
  pnut_notifications_typing_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notifs_questions(FAR struct pnut_notifications_server_s *server,
                             FAR const struct pnut_request_s *req,
                             FAR const
                             pnut_notifications_questions_request_t *in,
                             FAR void *arg)
{
  pnut_notifications_questions_t out;

  memset(&out, 0, sizeof(out));
  if (g_notifs_asking > 0)
    {
      out.questions_count = 1;
      strcpy(out.questions[0].app, FAKE_NOTES);
      out.questions[0].held = 1;
    }

  pnut_notifications_questions_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notifs_before(FAR struct pnut_loop_s *loop)
{
  static const struct pnut_notifications_handlers_s handlers =
  {
    .list      = notifs_list,
    .typing    = notifs_typing,
    .questions = notifs_questions,
  };

  fakes_before(loop);
  g_notifs_asking = 0;
  assert_int_equal(pnut_notifications_info_advertise(loop, &g_notifs_info),
                   0);
  notifs_publish();
  assert_int_equal(pnut_notifications_serve(loop, "notifications", 0,
                                            &handlers, NULL, &g_notifs), 0);
}

static void notifs_after(void)
{
  pnut_notifications_close(&g_notifs);
  pnut_topic_unadvertise(g_notifs_info);
  fakes_after();
}

static void question_asked(void)
{
  g_notifs_asking = 1;
  notifs_publish();
}

static void question_waits(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_false(ui_options_open(&g_ui));
  press_back();
}

static void question_now(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_true(ui_options_open(&g_ui));
}

static void test_shake_question(void **state)
{
  static const struct step_s steps[] =
  {
    TO_THE_SHAKE,
    { 900, question_asked },
    { 1100, question_waits },
    { 1300, question_now },
    { 1320, NULL },
  };

  g_before = notifs_before;
  g_after  = notifs_after;
  g_notifications = "notifications";
  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_shake_page
 *
 * Description:
 *   A page of the system UI's own asks (Settings, before the first identity
 *   on a mesh): told that the screen comes, then how it ended, once; back
 *   on the page after.  Home with the shake up: told CANCELLED, once, the
 *   page then gone.  An app beneath the page goes: the page's shake stays.
 *   A page that takes its shake back as it hears that it comes: no screen.
 *   Back held cancels the shake over a page of Settings, and the page stays.
 ****************************************************************************/

static uint32_t g_page;
static int g_page_coming;
static int g_page_before;         /* ... as it was asked */
static int g_page_ends;
static int g_page_end;
static bool g_page_there;

static void page_told(FAR struct ui_s *ui, FAR void *arg, bool coming,
                      uint8_t end)
{
  assert_ptr_equal(arg, &g_page);
  g_page_there = ui_find(ui, g_page) != NULL;
  if (coming)
    {
      g_page_coming++;
      if (g_page_changes_mind)
        {
          scr_shake_gone(ui, arg, true);
        }

      return;
    }

  g_page_ends++;
  g_page_end = end;
}

static void page_open(void)
{
  g_page_coming = 0;
  g_page_ends   = 0;
  g_page_end    = -1;
  assert_int_equal(ui_push(&g_ui, &g_scr_menu, &g_ui_menu), 0);
  g_page = ui_top(&g_ui)->serial;
}

/* A page of Settings, over the first */

static void page_settings(void)
{
  page_open();
  assert_int_equal(ui_push(&g_ui, &g_scr_settings, NULL), 0);
  assert_int_equal(ui_push(&g_ui, &g_scr_font, NULL), 0);
  g_page = ui_top(&g_ui)->serial;
}

static void page_asks(void)
{
  g_page_before = g_page_coming;
  assert_int_equal(scr_shake(&g_ui, IDENTITY, g_page, 0, page_told,
                             &g_page), 0);
  assert_int_equal(g_page_coming, g_page_before); /* Not from within */
  assert_int_equal(scr_shake(&g_ui, IDENTITY, g_page, 0, page_told,
                             &g_page), -EBUSY);
  assert_int_equal(scr_shake(&g_ui, 0, g_page, 0, page_told, &g_page),
                   -EINVAL);
}

static void page_shaken(void)
{
  assert_int_equal(g_page_coming, 1);
  assert_int_equal(g_page_ends, 0);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  motion_says(5000, 0);
}

static void page_done(void)
{
  assert_int_equal(ui_top(&g_ui)->serial, g_page);
  assert_int_equal(g_page_ends, 1);
  assert_int_equal(g_page_end, DONE);
  assert_true(g_page_there);
  assert_int_equal(g_buzzes, 1);
}

static void page_home(void)
{
  assert_int_equal(g_page_coming, 2);
  goes_home();
}

static void page_gone(void)
{
  assert_int_equal(g_page_ends, 2);
  assert_int_equal(g_page_end, CANCELLED);
  assert_false(g_page_there);
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_home);
  assert_false(g_stream.open);
}

static void page_app_goes(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_non_null(host_app(&g_ui.host));
  goes_crash();
}

static void page_stays(void)
{
  assert_null(host_app(&g_ui.host));
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(g_page_ends, 0);
  assert_true(g_stream.open);
}

static void page_took_back(void)
{
  assert_int_equal(g_page_coming, 1);
  assert_int_equal(g_page_ends, 1);
  assert_int_equal(g_page_end, CANCELLED);
  assert_int_equal(ui_top(&g_ui)->serial, g_page);
  assert_false(on_stack());
  assert_false(g_stream.open);
  no_timers();
}

static void page_covered(void)
{
  assert_true(ui_top(&g_ui)->cls->full);
  assert_true(on_stack());
  assert_int_equal(g_page_coming, 1);
  assert_int_equal(g_page_ends, 0);
  call_tell(PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void page_uncovered(void)
{
  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_shake);
  assert_int_equal(g_page_ends, 0);
}

static void page_held(void)
{
  assert_int_equal(ui_top(&g_ui)->serial, g_page);
  assert_int_equal(g_page_ends, 1);
  assert_int_equal(g_page_end, CANCELLED);
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
}

static void test_shake_page(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, page_open },
    { 200, page_asks },
    { 700, page_shaken },
    { 900, page_done },
    { 920, page_asks },
    { 1400, page_home },
    { 1500, page_gone },
    { 1520, NULL },
  };

  static const struct step_s other[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 200, page_open },
    { 220, page_asks },
    { 700, page_app_goes },
    { 900, page_stays },
    { 920, NULL },
  };

  static const struct step_s call[] =
  {
    { 100, page_open },
    { 200, page_asks },
    { 300, under_rings },
    { 800 + PRESS, page_covered },
    { 1200 + PRESS, page_uncovered },
    { 1220 + PRESS, NULL },
  };

  static const struct step_s mind[] =
  {
    { 100, page_open },
    { 200, page_asks },
    { 700, page_took_back },
    { 720, NULL },
  };

  static const struct step_s held[] =
  {
    { 100, page_settings },
    { 200, page_asks },
    { 900, held_down },
    { 900 + SEEN + KEYMAP_DELAY_MS, page_held },
    { 920 + SEEN + KEYMAP_DELAY_MS, NULL },
  };

  run(STEPS(steps));

  teardown(state);
  setup(state);
  run(STEPS(other));

  teardown(state);
  setup(state);
  press_lasts();
  call_fakes();
  g_answers[0] = SILENT;
  run(STEPS(call));

  teardown(state);
  setup(state);
  g_page_changes_mind = true;
  run(STEPS(mind));

  teardown(state);
  setup(state);
  run(STEPS(held));
}

/****************************************************************************
 * Name: test_shake_off, test_shake_off_page
 *
 * Description:
 *   A system UI told that no movement gets into the random numbers
 *   (ui_config_s, shake), on a phone whose Motion works: nothing shown,
 *   Motion not asked, NOT_SHOWN in Shake's answer, for every key and with
 *   every press; an unknown key and no press are refused as ever.  A page
 *   of the system UI's own hears it too, from the loop, once, before a
 *   timer of no time at all that is started after its asking; neither
 *   Motion nor Haptics is connected to for it.  One that takes its shake
 *   back before that hears CANCELLED alone; and the system UI may stop
 *   before it.
 ****************************************************************************/

static void off_told(void)
{
  not_shown();
  assert_int_equal(g_shakes, 0);
  assert_null(g_ui.shake.motion.client);
  assert_false(g_ui.shake.haptics_open);
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
  no_timers();
  g_replies = 0;
  ask();                          /* The same press again */
}

static void off_press_used(void)
{
  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_NOT_BY_HAND);
  g_replies = 0;
  before_press();
}

static void off_unknown(void)
{
  ask_for(PASSWORD + 1);
}

static void off_malformed(void)
{
  assert_int_equal(g_replies, 1);
  assert_int_equal(g_reply_code, PNUT_UI_ERROR_CODE_MALFORMED);
  g_replies = 0;
  g_end     = -1;
  ask();                          /* The press was not used up by that */
}

static void test_shake_off(void **state)
{
  static const int keys[] =
  {
    IDENTITY, A_KEY, PASSWORD
  };

  static const struct step_s steps[] =
  {
    { 10, connect_app },
    { 40, open_app },
    { 80, show_node },
    { 300, before_press },
    { 320, ask },
    { 500, off_told },
    { 600, off_press_used },
    { 620, off_unknown },
    { 700, off_malformed },
    { 880, not_shown },
    { 900, NULL },
  };

  int i;

  for (i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); i++)
    {
      teardown(state);
      setup(state);
      g_no_shake = true;
      g_key      = keys[i];
      run(STEPS(steps));
      assert_int_equal(g_shakes, 0);
    }
}

static void off_page_next(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  assert_int_equal(g_page_ends, 1);
  assert_int_equal(g_page_end, NOT_SHOWN);
}

/* Looked at before the loop turns: the end of a shake lets go of both.  The
 * timer comes after the shake's own only if that one waits for nothing.
 */

static void off_page_asks(void)
{
  page_asks();
  assert_null(g_ui.shake.motion.client);
  assert_false(g_ui.shake.haptics_open);
  assert_int_equal(pnut_timer_start(g_loop, 0, 0, off_page_next, NULL,
                                    NULL), 0);
}

static void off_page_told(void)
{
  assert_int_equal(g_page_coming, 0);
  assert_int_equal(g_page_ends, 1);
  assert_int_equal(g_page_end, NOT_SHOWN);
  assert_true(g_page_there);
  assert_int_equal(ui_top(&g_ui)->serial, g_page);
  assert_int_equal(g_updates, g_marked);
  assert_int_equal(g_shakes, 0);
  no_timers();
}

static void off_page_takes_back(void)
{
  g_page_ends = 0;
  page_asks();
  scr_shake_gone(&g_ui, &g_page, true);
  assert_int_equal(g_page_ends, 1);
  assert_int_equal(g_page_end, CANCELLED);
}

static void off_page_took_back(void)
{
  assert_int_equal(g_page_coming, 0);
  assert_int_equal(g_page_ends, 1);
  no_timers();
}

static void off_page_stops(void)
{
  g_page_ends = 0;
  page_asks();
  pnut_loop_stop(g_loop, 0);
}

static void test_shake_off_page(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, page_open },
    { 600, mark },
    { 620, off_page_asks },
    { 800, off_page_told },
    { 820, off_page_takes_back },
    { 1000, off_page_took_back },
    { 1020, off_page_stops },
  };

  g_no_shake = true;
  run(STEPS(steps));
  assert_int_equal(g_page_ends, 0);
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
}

/****************************************************************************
 * Name: test_shake_stops
 *
 * Description:
 *   The system UI stops with the shake up, with its buzz not answered, and
 *   while Motion is asked for a page: nothing left behind.
 ****************************************************************************/

static void stops_done(void)
{
  motion_says(5000, 0);
}

static void stops_buzzing(void)
{
  assert_int_equal(g_buzzes, 1);
  assert_true(g_ui.shake.buzzing);
}

static void stops_asking(void)
{
  assert_int_equal(g_ui.shake.state, UI_SHAKE_ASKING);
}

static void test_shake_stops(void **state)
{
  static const struct step_s up[] =
  {
    TO_THE_SHAKE,
    { 900, still_now },
    { 920, NULL },
  };

  static const struct step_s buzzing[] =
  {
    TO_THE_SHAKE,
    { 900, stops_done },
    { 1000, stops_buzzing },
    { 1020, NULL },
  };

  static const struct step_s asking[] =
  {
    { 100, page_open },
    { 200, page_asks },
    { 300, stops_asking },
    { 320, NULL },
  };

  run(STEPS(up));
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
  assert_false(g_ui.shake.haptics_open);

  teardown(state);
  setup(state);
  g_no_buzz_answer = true;
  run(STEPS(buzzing));
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
  assert_false(g_ui.shake.haptics_open);

  teardown(state);
  setup(state);
  g_answers[0] = SILENT;
  run(STEPS(asking));
  assert_int_equal(g_ui.shake.state, UI_SHAKE_NONE);
  assert_false(g_ui.shake.haptics_open);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_shake_done, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_unseen, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_pictures, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_words, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_skip, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_skip_tapped, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_half_still, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_moving, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_back, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_back_held, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_centre, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_not_able, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_no_motion, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_asked_again, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_silent, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_stream_ends, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_time_over, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_new_stream, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_ends_each, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_fails, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_call, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_under_call, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_pin, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_app_goes, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_by_hand, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_text_by_hand, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_press_old, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_press_covered, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_shake_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_owed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_question, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_page, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_off, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_off_page, setup, teardown),
    cmocka_unit_test_setup_teardown(test_shake_stops, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_shake", tests, NULL, NULL);
}
