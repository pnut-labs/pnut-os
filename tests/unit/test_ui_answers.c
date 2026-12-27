/****************************************************************************
 * pnut-os/tests/unit/test_ui_answers.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Confirm with answers of its own (UiConfirm, app.c), shown by two made-up
 * apps: a game with an invitation of three answers, and one with a day's
 * meetings, of two and of one.  The heading starts with the app's name,
 * whatever the app says; the letters follow the options' rule; an answer is
 * chosen by Select, Enter, E, its letter or a tap, and told; Back cancels.
 * New, it takes no key or tap; too long for the screen, its words are cut.
 * The same asked again is not a new sheet, while there is memory to know
 * it by.  What a system UI of an older level makes of it.  The pictures go
 * to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include <pb_decode.h>

#include "fake_app.h"

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SCREEN      7             /* The app's screen, and its sheet */
#define SHEET       8
#define DOT         " \xc2\xb7 "
#define ANSWERED    PNUT_UI_INPUT_ACTION_ANSWER_CHOSEN
#define CANCELLED   PNUT_UI_INPUT_ACTION_CANCELLED

#define YES         21            /* The answers' ids */
#define NO          22
#define LATER       23

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

static bool g_seen[16];
static bool g_game;               /* The game's app, or the meetings' */
static int g_answers;             /* How many it asks with */
static uint32_t g_focus;
static uint32_t g_armed;          /* 0: as on the device */
static CODE void (*g_change)(FAR pnut_ui_show_request_t *in);
static pnut_ui_show_request_t g_show;
static pnut_ui_update_request_t g_update;
static size_t g_fail;             /* A malloc() of this size fails */
static FAR void *g_watched;       /* Whether this was freed */
static bool g_freed;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* malloc() and free(), the linker's --wrap */

FAR void *__real_malloc(size_t size);
FAR void *__wrap_malloc(size_t size);
void __real_free(FAR void *mem);
void __wrap_free(FAR void *mem);

FAR void *__wrap_malloc(size_t size)
{
  return g_fail != 0 && size == g_fail ? NULL : __real_malloc(size);
}

/* Once freed it is watched no more: its address may be another's next */

void __wrap_free(FAR void *mem)
{
  if (mem != NULL && mem == g_watched)
    {
      g_watched = NULL;
      g_freed   = true;
    }

  __real_free(mem);
}

/* The glass at once, and a question's half a second a tenth of one, but
 * where a test is about them
 */

static void connect_app(void)
{
  if (g_armed != 0)
    {
      g_ui.config.armed      = g_armed;
      g_ui.config.glass      = 1;
      g_ui.config.glass_full = 1;
      g_ui.panel_end         = 0;
      g_ui.panel_next        = 0;
    }

  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 48);
}

static FAR struct app_sheet_s *sheet(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->sheet;
}

static void list_row(FAR pnut_ui_list_t *list, FAR const char *title,
                     FAR const char *detail, FAR const char *value)
{
  FAR pnut_ui_row_t *row = &list->rows[list->rows_count];

  row->id = ++list->rows_count;
  list->count = list->rows_count;
  strcpy(row->title, title);
  strcpy(row->detail, detail);
  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  strcpy(row->value.text, value);
}

/* The app's screen: the games, or the day's meetings */

static void show_screen(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;
  FAR pnut_ui_list_t *list = &in->content.list;

  memset(in, 0, sizeof(*in));
  in->screen = SCREEN;
  strcpy(in->title, g_game ? "Games" : "Friday");
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  if (g_game)
    {
      list_row(list, "Phone, level 3",
               "You\xe2\x80\x99re white" DOT "your move", "7");
      list_row(list, "Rowan", "their move" DOT "sent 10:52", "3 h");
      list_row(list, "Phone, level 2", "You won", "Sun");
    }
  else
    {
      list_row(list, "Boat repair", "The boathouse", "09:00");
      list_row(list, "Lunch", "With Kasia", "12:30");
      list_row(list, "Choir", "Hall 2", "18:00");
    }

  app_send_show(&g_app, in);
}

static void answer(FAR pnut_ui_confirm_t *c, uint32_t id,
                   FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *a = &c->answers[c->answers_count++];

  a->id = id;
  strcpy(a->label, label);
  strcpy(a->letter, letter);
}

/* Its sheet over it, with as many answers as the test wants */

static void show_sheet(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;
  FAR pnut_ui_confirm_t *c = &in->content.confirm;

  memset(in, 0, sizeof(*in));
  in->screen = SHEET;
  in->sheet  = true;
  in->now    = true;
  in->focus  = g_focus;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  if (g_game)
    {
      strcpy(c->heading, "Over LoRa" DOT "2 hops");
      strcpy(c->question, "Ridge hut invites you to a game");
      strcpy(c->detail, "You play black. No time limit.");
      answer(c, YES, "Accept", "y");
      answer(c, NO, "Decline", "n");
      answer(c, LATER, "Later", "l");
    }
  else if (g_answers == 1)
    {
      strcpy(c->question, "Choir is cancelled");
      strcpy(c->detail, "Hall 2 is closed on Friday.");
      answer(c, YES, "Remove it", "r");
    }
  else
    {
      strcpy(c->heading, "Fri 25 Sep");
      strcpy(c->question, "Kasia invites you to Lunch");
      strcpy(c->detail, "12:30, at the harbour.");
      answer(c, YES, "Accept", "Y");
      answer(c, NO, "Decline", "N");
    }

  if (g_change != NULL)
    {
      g_change(in);
    }

  app_send_show(&g_app, in);
}

/* The labels of the sheet's question: 0 its heading, 1, 2; an answer's
 * letter
 */

static FAR const char *said(int i)
{
  FAR lv_obj_t *head = lv_obj_get_child(sheet()->box, 0);

  return lv_label_get_text(lv_obj_get_child(head, i));
}

static FAR const char *letter(int i)
{
  FAR lv_obj_t *row = sheet()->answer_rows[i];
  FAR lv_obj_t *label = lv_obj_get_child(row, 1);

  return lv_obj_check_type(label, &lv_label_class) ?
         lv_label_get_text(label) : "";
}

/* Whether a label under obj, not hidden, says text */

static bool shown_in(FAR lv_obj_t *obj, FAR const char *text)
{
  uint32_t i;

  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return false;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return true;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      if (shown_in(lv_obj_get_child(obj, i), text))
        {
          return true;
        }
    }

  return false;
}

/* Whether the last input told is this one, of the sheet, and it is closed */

static bool is_told(int action, uint32_t option)
{
  FAR const pnut_ui_event_t *ev = &g_app.events[g_app.nevents - 1];
  FAR const pnut_ui_input_t *in = &ev->kind.input;

  return ev->which_kind == PNUT_UI_EVENT_INPUT_TAG && in->screen == SHEET &&
         in->action == action && in->option == option && in->by_hand &&
         sheet()->screen == 0;
}

/****************************************************************************
 * Name: test_answers_three
 *
 * Description:
 *   A game's invitation: the app's name first in the heading, then its own
 *   words; the question, what it means, three answers with their letters,
 *   the first focused; Select and Back.  S and W move, never past the ends;
 *   Enter chooses, and the sheet goes.
 ****************************************************************************/

static void three_look(void)
{
  g_seen[0] = strcmp(said(0),
                     "DRAUGHTS" DOT "OVER LORA" DOT "2 HOPS") == 0 &&
              strcmp(said(1), "Ridge hut invites you to a game") == 0 &&
              strcmp(said(2), "You play black. No time limit.") == 0;
  g_seen[1] = sheet()->nanswers == 3 && sheet()->answer == 0 &&
              strcmp(letter(0), "Y") == 0 && strcmp(letter(1), "N") == 0 &&
              strcmp(letter(2), "L") == 0 &&
              shown_in(sheet()->keys, UI_T_SELECT) &&
              shown_in(sheet()->keys, UI_T_BACK) &&
              !shown_in(sheet()->keys, UI_T_CANCEL);
  save("app-answers-three");
  key('w', false);
  g_seen[2] = sheet()->answer == 0;
  key('s', false);
  key('s', false);
  key('s', false);
  g_seen[3] = sheet()->answer == 2;
  key('w', false);
  key(KEYMAP_ENTER, true);
}

static void three_told(void)
{
  g_seen[4] = is_told(ANSWERED, NO);
}

static void test_answers_three(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, three_look },
    { 1600, three_told },
    { 1700, NULL },
  };

  int i;

  g_game = true;
  g_manifest_name = "Draughts";
  write_manifest(FAKE_NOTES, "twofold", 2, g_templates);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_two
 *
 * Description:
 *   A meeting's invitation: two answers, capitals given for their letters.
 *   A letter chooses its answer, one that is none's nothing; a tap on a row
 *   chooses it, one on the question nothing; Select and E the one focused.
 ****************************************************************************/

static void two_letter(void)
{
  g_seen[0] = strcmp(said(0), "MEETINGS" DOT "FRI 25 SEP") == 0;
  save("app-answers-two");
  key('l', false);
  g_seen[1] = sheet()->screen == SHEET;
  key('n', false);
}

static void two_lettered(void)
{
  g_seen[2] = is_told(ANSWERED, NO);
  show_sheet();
}

static void two_tap(void)
{
  lv_area_t at;

  lv_obj_get_coords(sheet()->box, &at);
  tap(at.x1 + 20, at.y1 + 12);    /* The heading */
  tap(20, 100);                   /* Beside the sheet */
  g_seen[3] = sheet()->screen == SHEET;
  lv_obj_get_coords(sheet()->answer_rows[1], &at);
  tap(at.x1 + 20, at.y1 + 12);
}

static void two_tapped(void)
{
  g_seen[4] = is_told(ANSWERED, NO);
  show_sheet();
}

static void two_select(void)
{
  key(KEYMAP_F1, true);
}

static void two_selected(void)
{
  g_seen[5] = is_told(ANSWERED, YES);
  show_sheet();
}

static void two_e(void)
{
  key('e', false);
}

static void two_done(void)
{
  g_seen[6] = is_told(ANSWERED, YES);
}

static void test_answers_two(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, two_letter },
    { 1600, two_lettered },
    { 2300, two_tap },
    { 2400, two_tapped },
    { 3100, two_select },
    { 3200, two_selected },
    { 3900, two_e },
    { 4000, two_done },
    { 4100, NULL },
  };

  int i;

  run(steps, 13);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_one
 *
 * Description:
 *   One answer, and no words after the app's name.  Back, by its softkey
 *   and by Q, cancels.  The focus is on the answer the app names.
 ****************************************************************************/

static void one_look(void)
{
  g_seen[0] = strcmp(said(0), "MEETINGS") == 0 && sheet()->nanswers == 1;
  save("app-answers-one");
  key(KEYMAP_F3, true);
}

static void one_cancelled(void)
{
  g_seen[1] = is_told(CANCELLED, 0);
  g_answers = 2;
  g_focus = NO;
  show_sheet();
}

static void one_back(void)
{
  g_seen[2] = sheet()->answer == 1;
  key('q', false);
}

static void one_backed(void)
{
  g_seen[3] = is_told(CANCELLED, 0);
}

static void test_answers_one(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, one_look },
    { 1600, one_cancelled },
    { 2300, one_back },
    { 2400, one_backed },
    { 2500, NULL },
  };

  int i;

  g_answers = 1;
  run(steps, 9);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_letters
 *
 * Description:
 *   A letter the keys steer with, one used already and one that is no
 *   letter are left off: S moves, and the answers are still reached.
 ****************************************************************************/

static void letters_change(FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_confirm_t *c = &in->content.confirm;

  strcpy(c->answers[0].letter, "d");
  strcpy(c->answers[1].letter, "m");
  answer(c, LATER, "Maybe", "M");
}

static void letters_look(void)
{
  g_seen[0] = strcmp(letter(0), "") == 0 && strcmp(letter(1), "M") == 0 &&
              strcmp(letter(2), "") == 0;
  key('d', false);
  g_seen[1] = sheet()->screen == SHEET && sheet()->answer == 0;
  key('m', false);
}

static void letters_told(void)
{
  g_seen[2] = is_told(ANSWERED, NO);
}

static void test_answers_letters(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, letters_look },
    { 1600, letters_told },
    { 1700, NULL },
  };

  int i;

  g_change = letters_change;
  run(steps, 7);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_name
 *
 * Description:
 *   The app's name is always there, whole, and first: words too long are
 *   cut, words that would look like more of the heading's own stay behind
 *   it, and a line feed or a control among them shows as its bytes.  A name
 *   as wide as the sheet leaves the words out, and one wider is cut.
 ****************************************************************************/

static void name_change(FAR pnut_ui_show_request_t *in)
{
  strcpy(in->content.confirm.heading, "\nPermission" DOT "the system");
}

static void name_look(void)
{
  g_seen[0] = strncmp(said(0), "MEETINGS" DOT "\\X0APERMI", 20) == 0 &&
              strcmp(said(0) + strlen(said(0)) - 3, "\xe2\x80\xa6") == 0;
}

static void name_wide_look(void)
{
  g_seen[0] = strcmp(said(0), "WINTER MOORINGS AND MORE BOATS") == 0;
}

static void name_wider_look(void)
{
  g_seen[0] = strncmp(said(0), "MOORINGS WITH MORE WARM", 23) == 0 &&
              strcmp(said(0) + strlen(said(0)) - 3, "\xe2\x80\xa6") == 0;
}

static void test_answers_name(void **state)
{
  static FAR const char * const names[] =
  {
    "Meetings", "Winter moorings and more boats",
    "Moorings with more warm harbours"
  };

  static CODE void (* const looks[])(void) =
  {
    name_look, name_wide_look, name_wider_look
  };

  struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 400, NULL },
    { 500, NULL },
  };

  int i;

  g_change = name_change;
  for (i = 0; i < 3; i++)
    {
      g_manifest_name = names[i];
      write_manifest(FAKE_NOTES, "calendar", 2, g_templates);
      g_seen[0] = false;
      steps[4].run = looks[i];
      run(steps, 6);
      assert_true(g_seen[0]);
    }
}

/****************************************************************************
 * Name: test_answers_new
 *
 * Description:
 *   A sheet that comes while the owner types for the screen beneath: a
 *   letter of an answer's, Enter, Back and a tap where an answer is are not
 *   taken before the glass shows it, 0.72 s after a partial refresh began,
 *   and half a second more; then they are.
 ****************************************************************************/

static void new_early(void)
{
  lv_area_t at;

  g_seen[0] = sheet()->screen == SHEET && sheet()->answer == 0;
  key('n', false);
  key(KEYMAP_ENTER, true);
  key(KEYMAP_F3, true);
  key('s', false);
  lv_obj_get_coords(sheet()->answer_rows[0], &at);
  tap(at.x1 + 20, at.y1 + 12);
}

static void new_still(void)
{
  g_seen[1] = sheet()->screen == SHEET && sheet()->answer == 0;
  new_early();
}

static void new_late(void)
{
  g_seen[2] = sheet()->screen == SHEET;
  key('n', false);
}

static void new_told(void)
{
  g_seen[3] = is_told(ANSWERED, NO);
}

static void test_answers_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 2000, show_sheet },
    { 2010, new_early },
    { 2900, new_still },
    { 3500, new_late },
    { 3600, new_told },
    { 3700, NULL },
  };

  int i;

  g_armed = 0;
  run(steps, 9);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_again
 *
 * Description:
 *   The same sheet shown again and again, and the screen beneath changed by
 *   an Update: it is left as it is, so its answers are taken once the glass
 *   has shown it for half a second, however often it came since, and the one
 *   moved to stays focused.  One of the same id that asks anything else is
 *   new, and waits again; so is one of another id that asks the same, and
 *   the same one after a Show of the screen beneath, which closed it.
 ****************************************************************************/

enum again_e
{
  AGAIN_SAME = 0,
  AGAIN_HEADING,
  AGAIN_QUESTION,
  AGAIN_DETAIL,
  AGAIN_LABEL,
  AGAIN_LETTER,
  AGAIN_ID,
  AGAIN_FEWER,
  AGAIN_FOCUS,
  AGAIN_SHEET,
  AGAIN_BENEATH,
  AGAIN_LAST = AGAIN_BENEATH
};

static int g_again;               /* What the last Show changes */
static bool g_last;

static void again_change(FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_confirm_t *c = &in->content.confirm;

  switch (g_last ? g_again : AGAIN_SAME)
    {
      case AGAIN_HEADING:
        strcpy(c->heading, "Sat 26 Sep");
        break;

      case AGAIN_QUESTION:
        strcpy(c->question, "Kasia invites you to Dinner");
        break;

      case AGAIN_DETAIL:
        strcpy(c->detail, "19:30, at the harbour.");
        break;

      case AGAIN_LABEL:
        strcpy(c->answers[0].label, "Accept all");
        break;

      case AGAIN_LETTER:
        strcpy(c->answers[0].letter, "K");
        break;

      case AGAIN_ID:
        c->answers[0].id = LATER;
        break;

      case AGAIN_FEWER:
        c->answers_count = 1;
        break;

      case AGAIN_FOCUS:
        in->focus = YES;
        break;

      case AGAIN_SHEET:
        in->screen = SHEET + 1;
        break;

      default:
        break;
    }
}

static void again_step(void)
{
  g_seen[0] = sheet()->screen == SHEET;
  memset(&g_update, 0, sizeof(g_update));
  g_update.screen = SCREEN;
  g_update.which_change = PNUT_UI_UPDATE_REQUEST_TITLE_TAG;
  strcpy(g_update.change.title, "Saturday");
  app_send_update(&g_app, &g_update);
  show_sheet();
}

static void again_last(void)
{
  g_last = true;
  if (g_again == AGAIN_BENEATH)
    {
      show_screen();
    }

  show_sheet();
}

static void again_key(void)
{
  key('s', false);
  show_sheet();
}

static void again_enter(void)
{
  g_seen[1] = sheet()->screen == SHEET + (g_again == AGAIN_SHEET ? 1 : 0) &&
              sheet()->answer == (g_again == AGAIN_SAME ? 1 : 0);
  key(KEYMAP_ENTER, true);
}

static void again_look(void)
{
  g_seen[2] = g_again == AGAIN_SAME ? is_told(ANSWERED, NO) :
                                      sheet()->screen != 0;
}

static void again_later(void)
{
  key(KEYMAP_ENTER, true);
}

static void again_told(void)
{
  g_seen[3] = sheet()->screen == 0;
}

static void test_answers_again(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 600, show_sheet },
    { 750, again_step },
    { 900, again_last },
    { 1120, again_key },
    { 1160, again_enter },
    { 1200, again_look },
    { 2000, again_later },
    { 2100, again_told },
    { 2200, NULL },
  };

  int i;

  g_change = again_change;
  g_armed = 400;
  for (g_again = AGAIN_SAME; g_again <= AGAIN_LAST; g_again++)
    {
      memset(g_seen, 0, sizeof(g_seen));
      g_last = false;
      run(steps, 12);
      for (i = 0; i < 4; i++)
        {
          if (!g_seen[i])
            {
              printf("change %d, look %d\n", g_again, i);
            }

          assert_true(g_seen[i]);
        }
    }
}

/****************************************************************************
 * Name: test_answers_asked
 *
 * Description:
 *   What the sheet asks is kept while it is open and no longer: the same
 *   sheet shown again keeps it, and it is freed as another takes its place,
 *   as it is answered, and as its screen goes with it open.
 ****************************************************************************/

static void asked_watch(void)
{
  g_watched = sheet()->asked;
  g_freed   = false;
}

static void asked_same(void)
{
  asked_watch();
  show_sheet();
}

static void asked_changed(void)
{
  g_seen[0] = sheet()->asked != NULL && sheet()->asked == g_watched &&
              !g_freed;
  g_last = true;
  show_sheet();
}

static void asked_enter(void)
{
  g_seen[1] = sheet()->asked != NULL && g_freed;
  asked_watch();
  key(KEYMAP_ENTER, true);
}

static void asked_none(void)
{
  g_seen[2] = is_told(ANSWERED, YES) && sheet()->asked == NULL && g_freed;
  g_last = false;
  show_sheet();
}

static void asked_gone(void)
{
  asked_watch();
  show_screen();
}

static void asked_look(void)
{
  g_seen[3] = sheet()->screen == 0 && g_freed;
}

static void test_answers_asked(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 600, show_sheet },
    { 750, asked_same },
    { 900, asked_changed },
    { 2000, asked_enter },
    { 2100, asked_none },
    { 2300, asked_gone },
    { 2400, asked_look },
    { 2500, NULL },
  };

  int i;

  g_change = again_change;
  g_again  = AGAIN_LABEL;
  g_last   = false;
  g_armed  = 400;
  run(steps, 11);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_memory
 *
 * Description:
 *   No memory to keep what the sheet asks: it is shown all the same, and
 *   shown again it is new each time, never taken for the one before it, so
 *   its answers wait; the app at rest, they are taken.
 ****************************************************************************/

static void memory_show(void)
{
  g_fail = sizeof(struct app_asked_s);
  show_sheet();
}

static void memory_again(void)
{
  g_seen[0] = sheet()->screen == SHEET && sheet()->nanswers == 2 &&
              sheet()->asked == NULL && g_app.status == PNUT_STATUS_OK;
  show_sheet();
}

static void memory_key(void)
{
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void memory_later(void)
{
  g_seen[1] = sheet()->screen == SHEET && sheet()->answer == 0;
  key(KEYMAP_ENTER, true);
}

static void memory_told(void)
{
  g_seen[2] = is_told(ANSWERED, YES);
}

static void test_answers_memory(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 600, memory_show },
    { 750, memory_again },
    { 900, show_sheet },
    { 1160, memory_key },
    { 2000, memory_later },
    { 2100, memory_told },
    { 2200, NULL },
  };

  int i;

  g_armed = 400;
  run(steps, 10);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_long
 *
 * Description:
 *   Every text at its limit, with three answers: the sheet stays below the
 *   header, so that whose screen it is over is seen; the question takes 3
 *   lines, the detail what they leave, each cut with an ellipsis; an
 *   answer's label stops before its letter.  With one answer there is room
 *   for more of the detail.
 ****************************************************************************/

static void long_fill(FAR char *out, size_t size, FAR const char *words)
{
  size_t len = strlen(words);
  size_t i;

  for (i = 0; i + 1 < size; i++)
    {
      out[i] = words[i % len];
    }

  out[i] = '\0';
}

static void long_change(FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_confirm_t *c = &in->content.confirm;

  long_fill(c->question, sizeof(c->question),
            "Wide moorings at high water ");
  long_fill(c->detail, sizeof(c->detail), "Many warm harbours wait. ");
  long_fill(c->answers[0].label, sizeof(c->answers[0].label), "Maybe ");
  if (g_answers == 3)
    {
      answer(c, LATER, "Later", "l");
    }
}

static int long_lines(int i, FAR const lv_font_t *font)
{
  FAR lv_obj_t *head = lv_obj_get_child(sheet()->box, 0);

  return lv_obj_get_height(lv_obj_get_child(head, i)) /
         lv_font_get_line_height(font);
}

static void long_look(void)
{
  lv_area_t at;
  lv_area_t by;

  lv_obj_get_coords(sheet()->box, &at);
  g_seen[0] = at.y1 >= BLOCK_HEADER_H && at.y2 == 320 - 40 - 1;
  g_seen[1] = long_lines(1, &g_ui_text_bold) == 3 &&
              strcmp(said(1) + strlen(said(1)) - 3, "\xe2\x80\xa6") == 0 &&
              strcmp(said(2) + strlen(said(2)) - 3, "\xe2\x80\xa6") == 0;
  g_seen[2] = long_lines(2, &g_ui_text) >= 2;
  lv_obj_get_coords(lv_obj_get_child(sheet()->answer_rows[0], 0), &at);
  lv_obj_get_coords(lv_obj_get_child(sheet()->answer_rows[0], 1), &by);
  g_seen[4] = at.x2 < by.x1 &&
              lv_obj_get_height(lv_obj_get_child(
                                  sheet()->answer_rows[0], 0)) ==
              lv_font_get_line_height(&g_ui_text_bold);
  save("app-answers-long");
  g_answers = 1;
  show_sheet();
}

static void long_one(void)
{
  g_seen[3] = long_lines(2, &g_ui_text) > 4 && sheet()->nanswers == 1;
}

static void test_answers_long(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, long_look },
    { 2200, long_one },
    { 2300, NULL },
  };

  int i;

  g_change = long_change;
  g_answers = 3;
  run(steps, 7);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_kept
 *
 * Description:
 *   A sheet that takes the place of another, its answers new again.  The
 *   notification centre over it, and back: it is still there, and answered.
 *   The app's Show of the screen beneath takes it off.
 ****************************************************************************/

static void kept_centre(void)
{
  g_answers = 1;
  show_sheet();
}

static void kept_open(void)
{
  g_seen[0] = sheet()->nanswers == 1;
  input_key(&g_input, KEYMAP_ALT, true, true);
  key('n', false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void kept_back(void)
{
  g_seen[1] = ui_top(&g_ui)->cls == &g_scr_notifs;
  key(KEYMAP_F3, true);
}

static void kept_look(void)
{
  g_seen[2] = sheet()->screen == SHEET;
  key('r', false);
}

static void kept_told(void)
{
  g_seen[3] = is_told(ANSWERED, YES);
  show_sheet();
}

static void kept_over(void)
{
  g_seen[4] = sheet()->screen == SHEET;
  show_screen();
}

static void kept_gone(void)
{
  g_seen[5] = sheet()->screen == 0;
}

static void test_answers_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, kept_centre },
    { 2300, kept_open },
    { 3000, kept_back },
    { 3700, kept_look },
    { 3800, kept_told },
    { 4500, kept_over },
    { 4600, kept_gone },
    { 4700, NULL },
  };

  int i;

  run(steps, 12);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_answers_older
 *
 * Description:
 *   A system UI below level 7 skips the fields it does not know as it
 *   decodes them: the same message without them is a plain Confirm, with
 *   the app's own word for yes, or OK, beside Cancel, answered CONFIRMED.
 *   So an app that sent answers to it would lose all but one.
 ****************************************************************************/

/* UiConfirm as level 1 had it: its fields past the third passed over */

static void older_change(FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_confirm_t *c = &in->content.confirm;
  uint8_t all[PNUT_UI_CONFIRM_SIZE];
  uint8_t known[PNUT_UI_CONFIRM_SIZE];
  pb_ostream_t out = pb_ostream_from_buffer(all, sizeof(all));
  pb_istream_t from;
  pb_wire_type_t type;
  uint32_t tag;
  size_t len = 0;
  size_t at;
  bool eof;

  assert_true(pb_encode(&out, PNUT_UI_CONFIRM_FIELDS, c));
  from = pb_istream_from_buffer(all, out.bytes_written);
  for (; ; )
    {
      at = out.bytes_written - from.bytes_left;
      if (!pb_decode_tag(&from, &type, &tag, &eof))
        {
          break;
        }

      assert_true(pb_skip_field(&from, type));
      if (tag <= 3)
        {
          memcpy(known + len, all + at,
                 out.bytes_written - from.bytes_left - at);
          len += out.bytes_written - from.bytes_left - at;
        }
    }

  assert_true(eof);
  from = pb_istream_from_buffer(known, len);
  assert_true(pb_decode(&from, PNUT_UI_CONFIRM_FIELDS, c));
}

static void older_look(void)
{
  g_seen[0] = sheet()->kind == APP_SHEET_CONFIRM &&
              strcmp(sheet()->confirm, UI_T_OK) == 0;
  save("app-answers-older");
  key(KEYMAP_ENTER, true);
}

static void older_told(void)
{
  g_seen[1] = is_told(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void test_answers_older(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 1500, older_look },
    { 1600, older_told },
    { 1700, NULL },
  };

  g_change = older_change;
  run(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_answers_refused
 *
 * Description:
 *   MALFORMED: an answer with an id of 0, one with no label, two of one id,
 *   a focus on none of them.
 ****************************************************************************/

static int g_bad;

static void refused_change(FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_confirm_t *c = &in->content.confirm;

  switch (g_bad)
    {
      case 0:
        c->answers[1].id = 0;
        break;

      case 1:
        c->answers[1].label[0] = '\0';
        break;

      case 2:
        c->answers[1].id = c->answers[0].id;
        break;

      default:
        in->focus = LATER;
        break;
    }
}

static void test_answers_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, show_sheet },
    { 400, NULL },
  };

  g_change = refused_change;
  for (g_bad = 0; g_bad < 4; g_bad++)
    {
      run(steps, 5);
      assert_int_equal(g_app.replies, 2);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
      assert_int_equal(g_app.code, PNUT_UI_ERROR_CODE_MALFORMED);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  g_game = false;
  g_answers = 2;
  g_focus = 0;
  g_armed = 100;
  g_change = NULL;
  g_fail = 0;
  g_manifest_name = "Meetings";
  write_manifest(FAKE_NOTES, "calendar", 2, g_templates);
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_answers_three, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_two, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_one, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_letters, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_name, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_new, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_again, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_asked, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_memory, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_long, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_kept, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_older, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_answers_refused, setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_answers", tests, NULL, NULL);
}
