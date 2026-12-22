/****************************************************************************
 * pnut-os/src/commands/uidemo.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* uidemo: an app from the developer's shell (RFC 0037), to see the
 * system UI's templates on the device.  It opens as org.pnut.demo, shows
 * the template named, with made-up content, and prints every event; Back
 * on its screen leaves.
 *
 *   uidemo list       a List of 40 rows, pulled a page at a time
 *   uidemo detail     a Detail, with a level (a volume) stepped in place
 *   uidemo empty      an Empty
 *   uidemo confirm    a List, and a Confirm sheet over it
 *   uidemo busy       a Busy screen whose bar fills, then a List
 *   uidemo conversation  a thread: what is sent becomes a bubble, the
 *                     hint counts the draft, older bubbles a page above
 *   uidemo editor     a note typed in the Editor (level 4): each text it
 *                     sends up is read back (its size printed, never its
 *                     words); Done shows it read-only, whose Edit types
 *                     again
 *   uidemo reader     the same, read-only first
 *   uidemo month      a Month (Cal-Month) of made-up events: each day the
 *                     grid moves to answered with its marks and events
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "pnut/ui.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define UIDEMO_SERVICE  "ui"
#define UIDEMO_ID       "org.pnut.demo"
#define UIDEMO_CREDIT   8
#define UIDEMO_ROWS     40
#define UIDEMO_STEP_MS  1000

/* Rows a message carries (ui.proto) */

#define UIDEMO_PAGE \
  (sizeof(((FAR pnut_ui_rows_request_t *)0)->rows) / \
   sizeof(((FAR pnut_ui_rows_request_t *)0)->rows[0]))

/* The demo's screens' ids */

#define UIDEMO_LIST     1
#define UIDEMO_DETAIL   2
#define UIDEMO_EMPTY    3
#define UIDEMO_BUSY     4
#define UIDEMO_SHEET    5
#define UIDEMO_CONV     6
#define UIDEMO_FORM     7         /* Its rows, and the pickers they open */
#define UIDEMO_PICK     8
#define UIDEMO_CHOICE   9
#define UIDEMO_EDITOR   10        /* The note typed, and read */
#define UIDEMO_READER   11
#define UIDEMO_MONTH    12

#define UIDEMO_ROW_NAME    1
#define UIDEMO_ROW_REGION  2
#define UIDEMO_ROW_POWER   3
#define UIDEMO_ROW_RELAY   4
#define UIDEMO_ROW_DAY     5
#define UIDEMO_ROW_TIME    6

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct uidemo_s
{
  struct pnut_module_s module;    /* First */
  FAR const char *what;
  struct pnut_ui_client_s client;
  bool open;
  bool opened;
  uint16_t stream;
  FAR struct pnut_timer_s *timer;
  uint32_t progress;
  bool confirm;                   /* The Confirm, once the List is shown */
  bool shown;                     /* The first screen answered */
  bool leaving;

  /* The requests: large (a List is up to 3.5 KB), so in this state, from
   * the heap, in external memory
   */

  pnut_ui_show_request_t show;
  pnut_ui_rows_request_t rows;
  pnut_ui_update_request_t update;
  pnut_ui_bubbles_request_t bubbles;
  uint32_t sent;                  /* Bubbles sent from the composer */

  /* The Form's values, as the owner sets them */

  uint8_t region;
  int64_t power;
  bool relay;
  pnut_ui_day_t day;
  uint32_t minutes;
  char name[65];

  /* The Editor's note, as last read back (one chunk at most), and its
   * chunk going down
   */

  char note[1024];
  pnut_ui_text_request_t text;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void uidemo_confirm(FAR struct uidemo_s *d);
static void uidemo_form(FAR struct uidemo_s *d);
static void uidemo_choice(FAR struct uidemo_s *d);
static void uidemo_editor(FAR struct uidemo_s *d, bool read_only);
static void uidemo_change(FAR struct uidemo_s *d);
static void uidemo_month(FAR struct uidemo_s *d);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_uidemo_regions[3] =
{
  "EU 868", "US 915", "AU 915"
};

static FAR const char * const g_uidemo_names[] =
{
  "Ola", "Tomek", "Bank", "Base camp", "Mama", "Kasia", "Piotr", "Ania"
};

static FAR const char * const g_uidemo_lines[] =
{
  "Are we still on for Thursday?", "Invoice is in your email",
  "One-time code", "Reached the hut, all fine"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void uidemo_stop(FAR struct uidemo_s *d, int ret)
{
  pnut_loop_stop(d->module.loop, ret);
}

static void uidemo_done(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct uidemo_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      printf("uidemo: answered %d, code %u\n", status,
             err != NULL ? (unsigned)err->code : 0);
    }

  if (d->leaving)
    {
      uidemo_stop(d, 0);
    }
  else if (!d->shown)
    {
      /* The first screen: without it there is no Back to leave by */

      d->shown = true;
      if (status != PNUT_STATUS_OK)
        {
          uidemo_stop(d, -EINVAL);
        }
      else if (d->confirm)
        {
          /* One large request at a time: the sheet after the List */

          d->confirm = false;
          uidemo_confirm(d);
        }
    }
}

static void uidemo_row(FAR pnut_ui_row_t *row, uint32_t i)
{
  FAR const char *name = g_uidemo_names[i % 8];

  memset(row, 0, sizeof(*row));
  row->id = 100 + i;
  row->initials = true;
  row->lead[0] = name[0];
  row->lead[1] = name[1] >= 'a' && name[1] <= 'z' ? name[1] - 'a' + 'A' :
                 name[1];
  strlcpy(row->title, name, sizeof(row->title));
  strlcpy(row->detail, g_uidemo_lines[i % 4], sizeof(row->detail));
  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  snprintf(row->value.text, sizeof(row->value.text), "%02u:%02u",
           (unsigned)(9 + i % 12), (unsigned)(i * 7 % 60));
  row->unread = i % 5 == 0;
}

static void uidemo_send(FAR struct uidemo_s *d)
{
  int ret = pnut_ui_show(&d->client, &d->show, 3000, uidemo_done, d);

  if (ret < 0)
    {
      printf("uidemo: show: %d\n", ret);
      if (!d->shown)
        {
          uidemo_stop(d, ret);    /* No screen to leave by */
        }
    }
}

static void uidemo_list(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_LIST;
  strcpy(in->title, "Inbox");
  in->options_count = 2;
  in->options[0].id = 1;
  strcpy(in->options[0].label, "Call");
  strcpy(in->options[0].letter, "c");
  in->options[1].id = 2;
  strcpy(in->options[1].label, "Delete conversation");
  strcpy(in->options[1].letter, "x");
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = UIDEMO_ROWS;
  in->content.list.rows_count = sizeof(in->content.list.rows) /
                               sizeof(in->content.list.rows[0]);
  for (i = 0; i < in->content.list.rows_count; i++)
    {
      uidemo_row(&in->content.list.rows[i], i);
    }

  uidemo_send(d);
}

static void uidemo_detail(FAR struct uidemo_s *d)
{
  static FAR const char * const labels[4] =
    {
      "Mobile", "Email", "Birthday", "Last message"
    };

  static FAR const char * const values[4] =
    {
      "000 000 000", "someone@example.com", "14 March", "Mon, 18:20"
    };

  static FAR const char * const icons[4] =
    {
      "phone", "email", "", "messages"
    };

  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_item_t *level;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_DETAIL;
  strcpy(in->title, "Someone");
  strcpy(in->middle, "Call");
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  in->content.detail.items_count = 5;
  for (i = 0; i < 4; i++)
    {
      in->content.detail.items[i].id = i == 2 ? 0 : i + 1;
      strcpy(in->content.detail.items[i].label, labels[i]);
      in->content.detail.items[i].which_value = PNUT_UI_ITEM_TEXT_TAG;
      strcpy(in->content.detail.items[i].value.text, values[i]);
      strcpy(in->content.detail.items[i].icon, icons[i]);
    }

  /* A level, A and D or a tap on its bar's halves stepping it */

  level = &in->content.detail.items[4];
  level->id = 5;
  strcpy(level->label, "Volume");
  level->which_value = PNUT_UI_ITEM_LEVEL_TAG;
  level->value.level.value = 6;
  level->value.level.max = 10;

  uidemo_send(d);
}

static void uidemo_empty(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_EMPTY;
  strcpy(in->title, "Drafts");
  strcpy(in->middle, "New");
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strcpy(in->content.empty.heading, "No drafts");
  strcpy(in->content.empty.text, "Messages you leave unsent are kept here.");
  strcpy(in->content.empty.icon, "messages");
  uidemo_send(d);
}

static void uidemo_confirm(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in->content.confirm.question, "Delete conversation with Ola?");
  strcpy(in->content.confirm.detail,
         "Its messages are removed from this phone. This can't be undone.");
  strcpy(in->content.confirm.confirm, "Delete");
  uidemo_send(d);
}

static void uidemo_busy(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_BUSY;
  strcpy(in->title, "Demo");
  in->which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
  strcpy(in->content.busy.heading, "Counting");
  snprintf(in->content.busy.text, sizeof(in->content.busy.text),
           "%u of 100", (unsigned)d->progress);
  in->content.busy.cancel = true;
  in->content.busy.has_progress = true;
  in->content.busy.progress = d->progress;
  uidemo_send(d);
}

/* The Busy's bar fills a tenth a second, by Update; then the List */

static void uidemo_tick(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct uidemo_s *d = arg;
  FAR pnut_ui_update_request_t *in = &d->update;

  d->progress += 10;
  if (d->progress > 100)
    {
      pnut_timer_cancel(loop, d->timer);
      d->timer = NULL;
      uidemo_list(d);
      return;
    }

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_BUSY;
  in->which_change = PNUT_UI_UPDATE_REQUEST_BUSY_TAG;
  strcpy(in->change.busy.heading, "Counting");
  snprintf(in->change.busy.text, sizeof(in->change.busy.text), "%u of 100",
           (unsigned)d->progress);
  in->change.busy.cancel = true;
  in->change.busy.has_progress = true;
  in->change.busy.progress = d->progress;
  if (pnut_ui_update(&d->client, in, 3000, uidemo_done, d) < 0)
    {
      printf("uidemo: update not sent\n");
    }
}

/* A bubble of the made-up thread, minutes ago */

static void uidemo_bubble(FAR pnut_ui_bubble_t *b, uint32_t id, bool out,
                          FAR const char *text, int minutes, int mark)
{
  memset(b, 0, sizeof(*b));
  b->id   = id;
  b->out  = out;
  b->at   = time(NULL) - minutes * 60;
  b->mark = mark;
  strlcpy(b->text, text, sizeof(b->text));
  strlcpy(b->icon, "messages", sizeof(b->icon));
}

static void uidemo_conversation(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_conversation_t *c = &in->content.conversation;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_CONV;
  strlcpy(in->title, "Ola", sizeof(in->title));
  strlcpy(in->middle, "Send", sizeof(in->middle));
  in->options_count = 1;
  in->options[0].id = 1;
  strlcpy(in->options[0].label, "Delete message",
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "x", sizeof(in->options[0].letter));
  in->which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  c->bubbles_count = 4;
  uidemo_bubble(&c->bubbles[0], 1, false, "Are we still on for Thursday?",
                15, PNUT_UI_BUBBLE_MARK_NONE);
  uidemo_bubble(&c->bubbles[1], 2, true, "Yes, 18:00 at the station", 12,
                PNUT_UI_BUBBLE_MARK_DELIVERED);
  uidemo_bubble(&c->bubbles[2], 3, false, "No signal here, on the mesh", 9,
                PNUT_UI_BUBBLE_MARK_NONE);
  uidemo_bubble(&c->bubbles[3], 4, true, "OK, see you there", 5,
                PNUT_UI_BUBBLE_MARK_SENDING);
  c->more = true;
  c->has_field = true;
  strlcpy(c->field.placeholder, "Message", sizeof(c->field.placeholder));
  strlcpy(c->field.via, "SMS", sizeof(c->field.via));
  strlcpy(c->field.via_icon, "messages", sizeof(c->field.via_icon));
  c->field.live = true;
  uidemo_send(d);
}

/* An update of the thread, sent */

static void uidemo_change(FAR struct uidemo_s *d)
{
  if (pnut_ui_update(&d->client, &d->update, 3000, uidemo_done, d) < 0)
    {
      printf("uidemo: update not sent\n");
    }
}

/* The draft's length in characters against an SMS's 160, as the hint */

static void uidemo_count(FAR struct uidemo_s *d, FAR const char *text)
{
  size_t n = 0;

  for (; *text != '\0'; text++)
    {
      n += ((uint8_t)*text & 0xc0) != 0x80;
    }

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = UIDEMO_CONV;
  d->update.quiet = true;         /* A counter (RFC 0037, E-paper) */
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
  snprintf(d->update.change.hint, sizeof(d->update.change.hint),
           "%zu/160", n);
  uidemo_change(d);
}

/* Sent from the composer: a bubble, the draft cleared */

static void uidemo_sent(FAR struct uidemo_s *d, FAR const char *text)
{
  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = UIDEMO_CONV;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
  uidemo_bubble(&d->update.change.bubble, 100 + d->sent++, true, text, 0,
                PNUT_UI_BUBBLE_MARK_SENDING);
  uidemo_change(d);

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = UIDEMO_CONV;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_DRAFT_TAG;
  uidemo_change(d);
}

/* The older page: three bubbles of yesterday, no more */

static void uidemo_older(FAR struct uidemo_s *d, uint32_t first)
{
  FAR pnut_ui_bubbles_request_t *in = &d->bubbles;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_CONV;
  in->first  = first;
  in->bubbles_count = 3;
  uidemo_bubble(&in->bubbles[0], 11, false, "Lunch tomorrow?", 24 * 60,
                PNUT_UI_BUBBLE_MARK_NONE);
  uidemo_bubble(&in->bubbles[1], 12, true, "Sure, 12:30", 24 * 60 - 3,
                PNUT_UI_BUBBLE_MARK_DELIVERED);
  uidemo_bubble(&in->bubbles[2], 13, false, "Great", 24 * 60 - 4,
                PNUT_UI_BUBBLE_MARK_NONE);
  if (pnut_ui_bubbles(&d->client, in, 3000, uidemo_done, d) < 0)
    {
      printf("uidemo: bubbles not sent\n");
    }
}

static void uidemo_first(FAR struct uidemo_s *d)
{
  if (strcmp(d->what, "conversation") == 0)
    {
      uidemo_conversation(d);
    }
  else if (strcmp(d->what, "form") == 0)
    {
      uidemo_form(d);
    }
  else if (strcmp(d->what, "choice") == 0)
    {
      uidemo_choice(d);
    }
  else if (strcmp(d->what, "editor") == 0 ||
           strcmp(d->what, "reader") == 0)
    {
      uidemo_editor(d, strcmp(d->what, "reader") == 0);
    }
  else if (strcmp(d->what, "detail") == 0)
    {
      uidemo_detail(d);
    }
  else if (strcmp(d->what, "month") == 0)
    {
      uidemo_month(d);
    }
  else if (strcmp(d->what, "empty") == 0)
    {
      uidemo_empty(d);
    }
  else if (strcmp(d->what, "busy") == 0)
    {
      uidemo_busy(d);
      if (pnut_timer_start(d->module.loop, UIDEMO_STEP_MS, UIDEMO_STEP_MS,
                           uidemo_tick, d, &d->timer) < 0)
        {
          printf("uidemo: no timer: the bar stays\n");
        }
    }
  else
    {
      d->confirm = strcmp(d->what, "confirm") == 0;
      uidemo_list(d);
    }
}

/* The Form (Cat-Form): a row of each kind */

static void uidemo_form_row(FAR struct uidemo_s *d,
                            FAR pnut_ui_form_row_t *r, uint32_t id)
{
  memset(r, 0, sizeof(*r));
  r->id = id;
  switch (id)
    {
      case UIDEMO_ROW_NAME:
        r->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
        strcpy(r->label, "Node name");
        r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
        strlcpy(r->value.text, d->name, sizeof(r->value.text));
        break;

      case UIDEMO_ROW_REGION:
        r->kind = PNUT_UI_FORM_ROW_KIND_CHOICE;
        strcpy(r->label, "Region");
        r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
        strcpy(r->value.text, g_uidemo_regions[d->region]);
        break;

      case UIDEMO_ROW_POWER:
        r->kind = PNUT_UI_FORM_ROW_KIND_VALUE;
        strcpy(r->label, "Transmit power");
        r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
        snprintf(r->value.text, sizeof(r->value.text), "%d dBm",
                 (int)d->power);
        break;

      case UIDEMO_ROW_RELAY:
        r->kind = PNUT_UI_FORM_ROW_KIND_SWITCH;
        strcpy(r->label, "Relay messages");
        r->which_value = PNUT_UI_FORM_ROW_ON_TAG;
        r->value.on = d->relay;
        break;

      case UIDEMO_ROW_DAY:
        r->kind = PNUT_UI_FORM_ROW_KIND_DATE;
        strcpy(r->label, "Day");
        r->which_value = PNUT_UI_FORM_ROW_DAY_TAG;
        r->value.day = d->day;
        break;

      default:
        r->kind = PNUT_UI_FORM_ROW_KIND_TIME;
        strcpy(r->label, "Time");
        r->which_value = PNUT_UI_FORM_ROW_MINUTES_TAG;
        r->value.minutes = d->minutes;
        break;
    }
}

static void uidemo_form(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_FORM;
  strcpy(in->title, "LoRa");
  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in->content.form.rows_count = 6;
  for (i = 0; i < 6; i++)
    {
      uidemo_form_row(d, &in->content.form.rows[i], i + 1);
    }

  uidemo_send(d);
}

/* A row's picker, as a sheet over the Form */

static void uidemo_pick(FAR struct uidemo_s *d, uint32_t row)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_PICK;
  in->sheet  = true;
  switch (row)
    {
      case UIDEMO_ROW_REGION:
        strcpy(in->title, "Region");
        in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
        in->content.choice.items_count = 3;
        for (i = 0; i < 3; i++)
          {
            in->content.choice.items[i].id = i + 1;
            strcpy(in->content.choice.items[i].title,
                   g_uidemo_regions[i]);
          }

        in->content.choice.chosen = d->region + 1;
        break;

      case UIDEMO_ROW_POWER:
        strcpy(in->title, "Transmit power");
        in->which_content = PNUT_UI_SHOW_REQUEST_NUMBER_TAG;
        in->content.number.value = d->power;
        in->content.number.min   = 1;
        in->content.number.max   = 22;
        strcpy(in->content.number.unit, "dBm");
        break;

      case UIDEMO_ROW_DAY:
        strcpy(in->title, "Day");
        in->which_content = PNUT_UI_SHOW_REQUEST_DATE_TAG;
        in->content.date.has_day = true;
        in->content.date.day = d->day;
        break;

      case UIDEMO_ROW_TIME:
        strcpy(in->title, "Time");
        in->which_content = PNUT_UI_SHOW_REQUEST_TIME_TAG;
        in->content.time.minutes = d->minutes;
        break;

      default:
        return;
    }

  uidemo_send(d);
}

/* A picker's answer: the row it was for, replaced */

static void uidemo_picked(FAR struct uidemo_s *d, uint32_t row)
{
  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = UIDEMO_FORM;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  uidemo_form_row(d, &d->update.change.form_row, row);
  uidemo_change(d);
}

/* Cat-Choice, on its screen */

static void uidemo_choice(FAR struct uidemo_s *d)
{
  static FAR const char * const items[3][2] =
  {
    { "Quality", "4 greys \xc2\xb7 slowest, cleanest" },
    { "Balanced", "Greys to read, fast to type" },
    { "Fast", "Black and white \xc2\xb7 most ghosting" }
  };

  FAR pnut_ui_show_request_t *in = &d->show;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_CHOICE;
  strcpy(in->title, "Refresh mode");
  in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  in->content.choice.items_count = 3;
  for (i = 0; i < 3; i++)
    {
      in->content.choice.items[i].id = i + 1;
      strcpy(in->content.choice.items[i].title, items[i][0]);
      strcpy(in->content.choice.items[i].detail, items[i][1]);
    }

  in->content.choice.chosen = 2;
  strcpy(in->content.choice.note,
         "A full refresh still cleans up after every 5 page turns.");
  uidemo_send(d);
}

/* The Editor (Cat-Editor, Note-Edit, Note-Read): the note's size in the
 * Show, its text after it in one chunk (Text)
 */

static void uidemo_editor(FAR struct uidemo_s *d, bool read_only)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  size_t len = strlen(d->note);

  memset(in, 0, sizeof(*in));
  in->screen = read_only ? UIDEMO_READER : UIDEMO_EDITOR;
  strcpy(in->title, read_only ? "Packing list" : "Editing");
  if (read_only)
    {
      strcpy(in->middle, "Edit");
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in->content.editor.size = len;
  in->content.editor.read_only = read_only;
  if (read_only)
    {
      strcpy(in->content.editor.line, "Trips \xc2\xb7 #hike");
    }

  uidemo_send(d);

  memset(&d->text, 0, sizeof(d->text));
  d->text.screen = in->screen;
  d->text.text.size = len;
  memcpy(d->text.text.bytes, d->note, len);
  if (len > 0 &&
      pnut_ui_text(&d->client, &d->text, 3000, uidemo_done, d) < 0)
    {
      printf("uidemo: text not sent\n");
    }
}

/* A text the Editor sent up, read back: its first chunk; Done shows it
 * read-only
 */

static void uidemo_read(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_text_chunk_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct uidemo_s *d = arg;
  size_t n;

  if (status != PNUT_STATUS_OK)
    {
      printf("uidemo: text not read: %d\n", status);
      return;
    }

  n = out->text.size < sizeof(d->note) - 1 ? out->text.size :
      sizeof(d->note) - 1;
  memcpy(d->note, out->text.bytes, n);
  d->note[n] = '\0';
  printf("uidemo: read %zu of %u bytes\n", n, (unsigned)out->size);
}

static void uidemo_edited(FAR struct uidemo_s *d,
                          FAR const pnut_ui_edited_t *ev)
{
  static FAR const char * const whys[] =
    {
      "after a pause", "done", "leaving"
    };

  pnut_ui_read_text_request_t in;

  printf("uidemo: text sent up %s: %u bytes, %s, cursor at %u\n",
         ev->why < 3 ? whys[ev->why] : "?", (unsigned)ev->size,
         ev->edited ? "typed into" : "as shown", (unsigned)ev->cursor);

  memset(&in, 0, sizeof(in));
  in.serial = ev->serial;
  if (pnut_ui_read_text(&d->client, &in, 3000, uidemo_read, d) < 0)
    {
      printf("uidemo: text not read\n");
    }

  if (ev->why == PNUT_UI_EDITED_WHY_DONE)
    {
      d->what = "reader";         /* What Shown shows again */
      uidemo_editor(d, true);
    }
}

/* The Month (Cal-Month): a month's made-up marks, a day's events, as
 * a calendar would give them for the day the grid moved to
 */

static void uidemo_month_of(FAR pnut_ui_month_t *m, FAR const pnut_ui_day_t
                            *day)
{
  FAR pnut_ui_month_event_t *e;
  uint32_t i;

  memset(m, 0, sizeof(*m));
  m->has_focus = true;
  m->focus = *day;
  for (i = 1; i <= 28; i++)
    {
      if (i % 2 == 0 || i % 3 == 0 || i % 5 == 0)
        {
          m->days[m->days_count].day  = i;
          m->days[m->days_count].dots = (i % 2 == 0) + (i % 5 == 0);
          m->days[m->days_count].bar  = i % 3 != 0 ?
            PNUT_UI_MONTH_DAY_BAR_NONE :
            i % 6 == 0 ? PNUT_UI_MONTH_DAY_BAR_LAST :
                         PNUT_UI_MONTH_DAY_BAR_FIRST;
          m->days_count++;
        }
    }

  i = day->day;
  if (i <= 28 && i % 3 == 0)
    {
      e = &m->events[m->events_count++];
      e->id = 1000 + i;
      e->all_day = true;
      strcpy(e->title, "Ada away");
      strcpy(e->value, i % 6 == 0 ? "2 / 2" : "1 / 2");
    }

  if (i <= 28 && i % 5 == 0)
    {
      e = &m->events[m->events_count++];
      e->id = 2000 + i;
      e->start = 9 * 60 + 30;
      e->has_end = true;
      e->end = 10 * 60;
      strcpy(e->title, "Dentist");
      strcpy(e->detail, "1 Example Street");
    }

  if (i <= 28 && i % 2 == 0)
    {
      e = &m->events[m->events_count++];
      e->id = 3000 + i;
      e->start = 18 * 60;
      e->has_end = true;
      e->end = 19 * 60;
      strcpy(e->title, "Meet Ada Example");
      strcpy(e->detail, "The station");
    }
}

static void uidemo_month(FAR struct uidemo_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_MONTH;
  strcpy(in->title, "Calendar");
  strcpy(in->middle, "Day");
  in->options_count = 1;
  in->options[0].id = 1;
  strcpy(in->options[0].label, "New event");
  strcpy(in->options[0].letter, "n");
  in->which_content = PNUT_UI_SHOW_REQUEST_MONTH_TAG;
  uidemo_month_of(&in->content.month, &d->day);
  uidemo_send(d);
}

static void uidemo_month_day(FAR struct uidemo_s *d,
                             FAR const pnut_ui_day_t *day)
{
  FAR pnut_ui_update_request_t *in = &d->update;

  printf("uidemo: day %u-%02u-%02u focused\n", (unsigned)day->year,
         (unsigned)day->month, (unsigned)day->day);
  d->day = *day;
  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_MONTH;
  in->which_change = PNUT_UI_UPDATE_REQUEST_MONTH_TAG;
  uidemo_month_of(&in->change.month, day);
  if (pnut_ui_update(&d->client, in, 3000, uidemo_done, d) < 0)
    {
      printf("uidemo: update not sent\n");
    }
}

static void uidemo_leave(FAR struct uidemo_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->timer != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->timer);
      d->timer = NULL;
    }

  memset(&in, 0, sizeof(in));
  d->leaving = true;
  if (pnut_ui_leave(&d->client, &in, 3000, uidemo_done, d) < 0)
    {
      uidemo_stop(d, 0);
    }
}

static void uidemo_rows(FAR struct uidemo_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = UIDEMO_LIST;
  in->first  = first;
  for (i = first; i < UIDEMO_ROWS && in->rows_count < UIDEMO_PAGE; i++)
    {
      uidemo_row(&in->rows[in->rows_count++], i);
    }

  if (pnut_ui_rows(&d->client, in, 3000, uidemo_done, d) < 0)
    {
      printf("uidemo: rows not sent\n");
    }
}

static void uidemo_input(FAR struct uidemo_s *d,
                         FAR const pnut_ui_input_t *in)
{
  static FAR const char * const actions[] =
    {
      "none", "row opened", "option chosen", "middle", "back", "confirmed",
      "cancelled", "value changed", "choice made", "date chosen",
      "time set", "value set"
    };

  printf("uidemo: screen %u: %s, row %u, option %u\n",
         (unsigned)in->screen,
         in->action < 12 ? actions[in->action] : "?",
         (unsigned)in->row, (unsigned)in->option);

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->screen == UIDEMO_FORM)
          {
            uidemo_pick(d, in->row);
          }
        break;

      case PNUT_UI_INPUT_ACTION_VALUE_CHANGED:
        if (in->which_value == PNUT_UI_INPUT_NUMBER_TAG)
          {
            printf("uidemo: level %lld\n", (long long)in->value.number);
          }
        else
          {
            d->relay = in->value.on;
          }
        break;

      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
        if (in->screen == UIDEMO_PICK && in->row >= 1 && in->row <= 3)
          {
            d->region = in->row - 1;
            uidemo_picked(d, UIDEMO_ROW_REGION);
          }
        break;

      case PNUT_UI_INPUT_ACTION_VALUE_SET:
        d->power = in->value.number;
        uidemo_picked(d, UIDEMO_ROW_POWER);
        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        if (in->screen == UIDEMO_READER)
          {
            d->what = "editor";
            uidemo_editor(d, false);
          }
        break;

      case PNUT_UI_INPUT_ACTION_DATE_CHOSEN:
        d->day = in->value.day;
        if (in->screen == UIDEMO_MONTH)
          {
            printf("uidemo: day %u-%02u-%02u chosen\n",
                   (unsigned)d->day.year, (unsigned)d->day.month,
                   (unsigned)d->day.day);
            break;
          }

        uidemo_picked(d, UIDEMO_ROW_DAY);
        break;

      case PNUT_UI_INPUT_ACTION_DAY_FOCUSED:
        uidemo_month_day(d, &in->value.day);
        break;

      case PNUT_UI_INPUT_ACTION_TIME_SET:
        d->minutes = in->value.minutes;
        uidemo_picked(d, UIDEMO_ROW_TIME);
        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        uidemo_leave(d);
        break;

      case PNUT_UI_INPUT_ACTION_CANCELLED:
        if (in->screen == UIDEMO_BUSY)
          {
            if (d->timer != NULL)
              {
                pnut_timer_cancel(d->module.loop, d->timer);
                d->timer = NULL;
              }

            uidemo_list(d);
          }
        break;

      default:
        break;
    }
}

static void uidemo_item(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_event_t *item, FAR void *arg)
{
  FAR struct uidemo_s *d = arg;

  if (item == NULL)
    {
      printf("uidemo: the system UI ended the session: %d\n", status);
      uidemo_stop(d, status == PNUT_STATUS_ENDED ? 0 : -EIO);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  switch (item->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        printf("uidemo: welcome, catalogue level %u, icon set %u\n",
               (unsigned)item->kind.welcome.level,
               (unsigned)item->kind.welcome.icon_set);
        uidemo_first(d);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        uidemo_input(d, &item->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        printf("uidemo: page needed from %u\n",
               (unsigned)item->kind.page.first);
        if (item->kind.page.screen == UIDEMO_CONV)
          {
            uidemo_older(d, item->kind.page.first);
          }
        else
          {
            uidemo_rows(d, item->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        printf("uidemo: text %s, %zu bytes\n",
               item->kind.text.live ? "echoed" :
               item->kind.text.submitted ? "submitted" : "left",
               strlen(item->kind.text.text));
        if (item->kind.text.row != 0)
          {
            strlcpy(d->name, item->kind.text.text, sizeof(d->name));
          }
        else if (item->kind.text.live)
          {
            uidemo_count(d, item->kind.text.text);
          }
        else
          {
            uidemo_sent(d, item->kind.text.text);
          }

        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        printf("uidemo: shown again\n");
        uidemo_first(d);
        break;

      case PNUT_UI_EVENT_EDITED_TAG:
        uidemo_edited(d, &item->kind.edited);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        uidemo_leave(d);
        break;

      default:
        break;
    }
}

static void uidemo_opened(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct uidemo_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      printf("uidemo: not opened: %d, code %u\n", status,
             err != NULL ? (unsigned)err->code : 0);
      uidemo_stop(d, status == PNUT_STATUS_DENIED ? -EPERM : -EIO);
    }
}

static void uidemo_state(FAR struct pnut_ui_client_s *client,
                         bool connected, FAR void *arg)
{
  FAR struct uidemo_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected || d->opened)
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.app, UIDEMO_ID, sizeof(in.app));
  in.level = 1;
  if (pnut_ui_open(client, &in, UIDEMO_CREDIT, 3000, uidemo_opened,
                   uidemo_item, d, &d->stream) == 0)
    {
      d->opened = true;
    }
  else
    {
      printf("uidemo: cannot open\n");
      uidemo_stop(d, -EIO);
    }
}

static int uidemo_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct uidemo_s *d = (FAR struct uidemo_s *)module;
  int ret;

  ret = pnut_ui_connect(loop, UIDEMO_SERVICE, uidemo_state, d, &d->client);
  if (ret < 0)
    {
      fprintf(stderr, "uidemo: cannot reach the system UI: %d\n", ret);
      return ret;
    }

  d->open = true;
  return OK;
}

static void uidemo_stopped(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop)
{
  FAR struct uidemo_s *d = (FAR struct uidemo_s *)module;

  if (d->timer != NULL)
    {
      pnut_timer_cancel(loop, d->timer);
      d->timer = NULL;
    }

  if (d->open)
    {
      pnut_ui_disconnect(&d->client);
      d->open = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  FAR struct uidemo_s *d;
  int ret;

  if (argc != 2 || (strcmp(argv[1], "list") != 0 &&
                    strcmp(argv[1], "detail") != 0 &&
                    strcmp(argv[1], "empty") != 0 &&
                    strcmp(argv[1], "confirm") != 0 &&
                    strcmp(argv[1], "busy") != 0 &&
                    strcmp(argv[1], "conversation") != 0 &&
                    strcmp(argv[1], "form") != 0 &&
                    strcmp(argv[1], "choice") != 0 &&
                    strcmp(argv[1], "editor") != 0 &&
                    strcmp(argv[1], "reader") != 0 &&
                    strcmp(argv[1], "month") != 0))
    {
      fprintf(stderr, "usage: uidemo list|detail|empty|confirm|busy|"
              "conversation|form|choice|editor|reader|month\n");
      return EXIT_FAILURE;
    }

  d = calloc(1, sizeof(*d));
  if (d == NULL)
    {
      fprintf(stderr, "uidemo: no memory\n");
      return EXIT_FAILURE;
    }

  d->what         = argv[1];
  d->power        = 14;
  d->relay        = true;
  d->day.year     = 2026;
  d->day.month    = 9;
  d->day.day      = 25;
  d->minutes      = 6 * 60 + 30;
  strcpy(d->name, "M-7F3A");
  strcpy(d->note, "# Packing list\n\nFor Sat\xe2\x80\x93Sun at Base camp. "
         "Pack the night before, the bus leaves at **06:40**.\n\n"
         "- [x] Sleeping bag\n- [x] Stove and gas\n- [ ] Head torch\n"
         "- [ ] 2-person tent, poles\n- [ ] Power bank");
  d->module.name  = "uidemo";
  d->module.start = uidemo_start;
  d->module.stop  = uidemo_stopped;

  pnut_loop_defaults(&config);
  config.name    = "uidemo";
  config.fds     = 3;
  config.timers  = 4;
  config.jobs    = 0;
  config.workers = 0;
  config.initctl = NULL;
  config.budget  = 0;           /* A command: no one else to serve */

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "uidemo: no loop: %d\n", ret);
      free(d);
      return EXIT_FAILURE;
    }

  ret = pnut_module_add(loop, &d->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  free(d);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
