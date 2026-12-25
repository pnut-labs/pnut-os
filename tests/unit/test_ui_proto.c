/****************************************************************************
 * pnut-os/tests/unit/test_ui_proto.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The apps' interface's messages (RFC 0037): every string at its limit,
 * the most rows and options, encode to exactly the most nanopb gives, and
 * that fits one message (RFC 0023); events come back as they went.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include <pnut/msg.h>

#include "pnut/manifest.pb.h"

#include "manifest.h"
#include "pnut/ui.pb.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A string field filled to its limit: max_size bytes, the NUL included */

#define FILL(field, c) \
  do \
    { \
      memset((field), (c), sizeof(field) - 1); \
      (field)[sizeof(field) - 1] = '\0'; \
    } \
  while (0)

static void fill_row(FAR pnut_ui_row_t *row, uint32_t id)
{
  row->id = 0xffffffff - id;
  FILL(row->lead, 'l');
  row->initials = true;
  FILL(row->title, 't');
  FILL(row->detail, 'd');
  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  FILL(row->value.text, 'v');
  row->unread  = true;
  row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
  row->acts    = true;
  row->has_box = true;
  row->box     = true;
}

static void fill_bubble(FAR pnut_ui_bubble_t *b, uint32_t id)
{
  b->id = 0xffffffff - id;
  b->out = true;
  FILL(b->text, 'x');
  b->cut = true;
  FILL(b->from, 'f');
  b->at = INT64_MIN;
  FILL(b->meta, 'm');
  FILL(b->icon, 'i');
  b->mark = PNUT_UI_BUBBLE_MARK_FAILED;
}

static void fill_screen(FAR pnut_ui_show_request_t *in)
{
  int i;

  in->screen = 0xffffffff;
  FILL(in->title, 'T');
  in->sheet = true;
  in->focus = 0xffffffff;
  FILL(in->middle, 'M');
  in->middle_off = true;
  FILL(in->middle_icon, 'I');
  in->now = true;
  in->quiet = true;
  in->has_tag = true;
  FILL(in->tag.text, 'a');
  in->tag.has_at = true;
  in->tag.at = INT64_MIN;

  in->options_count = sizeof(in->options) / sizeof(in->options[0]);
  for (i = 0; i < in->options_count; i++)
    {
      in->options[i].id = 0xffffffff - i;
      FILL(in->options[i].label, 'o');
      FILL(in->options[i].letter, 'X');
    }

  /* The header's views, every one at its limit (UiViews) */

  in->has_views = true;
  in->views.view = 0xffffffff;
  in->views.views_count = sizeof(in->views.views) /
                          sizeof(in->views.views[0]);
  for (i = 0; i < in->views.views_count; i++)
    {
      in->views.views[i].id = 0xffffffff - i;
      FILL(in->views.views[i].label, 'v');
      FILL(in->views.views[i].icon, 'i');
      in->views.views[i].has_count = true;
      in->views.views[i].count = 0xffffffff;
    }
}

/* Whether a message encodes into one message's payload; its size */

static size_t encoded(FAR const pb_msgdesc_t *fields, FAR const void *msg)
{
  static uint8_t buf[PNUT_MSG_PAYLOAD_MAX];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));

  assert_true(pb_encode(&out, fields, msg));
  return out.bytes_written;
}

/****************************************************************************
 * Name: test_show_fits
 *
 * Description:
 *   A List's Show at every limit, twenty rows and every option, fits one
 *   message (RFC 0023, RFC 0037): twenty rows a message.
 ****************************************************************************/

static void test_show_fits(void **state)
{
  static pnut_ui_show_request_t in;
  int i;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);

  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 0xffffffff;
  in.content.list.rows_count = 20;
  assert_int_equal(sizeof(in.content.list.rows) /
                   sizeof(in.content.list.rows[0]), 20);
  for (i = 0; i < 20; i++)
    {
      fill_row(&in.content.list.rows[i], i);
    }

  /* Within nanopb's bound, which a Conversation reaches */

  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);
  assert_true(PNUT_UI_SHOW_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);
}

/****************************************************************************
 * Name: test_conversation_fits
 *
 * Description:
 *   A Conversation's Show at every limit, six bubbles of 320 bytes and the
 *   composer's draft of 480, fits one message; so do a page of older
 *   bubbles and the owner's text sent up.
 ****************************************************************************/

static void test_conversation_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_bubbles_request_t page;
  static pnut_ui_event_t ev;
  int i;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  in.content.conversation.bubbles_count = 6;
  assert_int_equal(sizeof(in.content.conversation.bubbles) /
                   sizeof(in.content.conversation.bubbles[0]), 6);
  assert_int_equal(sizeof(in.content.conversation.bubbles[0].text), 321);
  for (i = 0; i < 6; i++)
    {
      fill_bubble(&in.content.conversation.bubbles[i], i);
    }

  in.content.conversation.more = true;
  in.content.conversation.has_field = true;
  FILL(in.content.conversation.field.text, 'd');
  assert_int_equal(sizeof(in.content.conversation.field.text), 481);
  FILL(in.content.conversation.field.hint, 'h');
  FILL(in.content.conversation.field.placeholder, 'p');
  FILL(in.content.conversation.field.via, 'v');
  FILL(in.content.conversation.field.via_icon, 'i');
  in.content.conversation.field.live = true;
  in.content.conversation.field.max = 0xffffffff;

  /* The largest Show there is: a Detail's is larger only as nanopb counts
   * it (test_chart_fits)
   */

  assert_int_equal(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in),
                   PNUT_UI_SHOW_REQUEST_SIZE - PNUT_UI_DETAIL_SIZE +
                   PNUT_UI_CONVERSATION_SIZE);
  assert_true(PNUT_UI_SHOW_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  memset(&page, 0, sizeof(page));
  page.screen = 0xffffffff;
  page.first  = 0xffffffff;
  page.more   = true;
  page.bubbles_count = 6;
  for (i = 0; i < 6; i++)
    {
      fill_bubble(&page.bubbles[i], i);
    }

  assert_int_equal(encoded(PNUT_UI_BUBBLES_REQUEST_FIELDS, &page),
                   PNUT_UI_BUBBLES_REQUEST_SIZE);
  assert_true(PNUT_UI_BUBBLES_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = 0xffffffff;
  FILL(ev.kind.text.text, 't');
  ev.kind.text.live = true;
  ev.kind.text.row = 0xffffffff;
  ev.kind.text.held = true;
  ev.kind.text.submitted = true;
  assert_true(encoded(PNUT_UI_EVENT_FIELDS, &ev) <= PNUT_UI_EVENT_SIZE);
}

/****************************************************************************
 * Name: test_rows_fits
 ****************************************************************************/

static void test_rows_fits(void **state)
{
  static pnut_ui_rows_request_t in;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = 0xffffffff;
  in.first  = 0xffffffff;
  in.rows_count = 20;
  assert_int_equal(sizeof(in.rows) / sizeof(in.rows[0]), 20);
  for (i = 0; i < 20; i++)
    {
      fill_row(&in.rows[i], i);
    }

  assert_int_equal(encoded(PNUT_UI_ROWS_REQUEST_FIELDS, &in),
                   PNUT_UI_ROWS_REQUEST_SIZE);
  assert_true(PNUT_UI_ROWS_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);
}

/****************************************************************************
 * Name: test_readout_fits
 *
 * Description:
 *   A Readout's Show at every limit (#142), six lines of history, the
 *   typed line, four rows, all four marked to be held, and eight keys,
 *   fits one message; so does its Update, all of it replaced.
 ****************************************************************************/

static void fill_readout(FAR pnut_ui_readout_t *r)
{
  int i;

  r->lines_count = sizeof(r->lines) / sizeof(r->lines[0]);
  assert_int_equal(r->lines_count, 6);
  for (i = 0; i < r->lines_count; i++)
    {
      FILL(r->lines[i].left, 'l');
      FILL(r->lines[i].right, 'r');
    }

  FILL(r->typed, '1');
  FILL(r->accept, 'a');
  r->max = 0xffffffff;
  r->live = true;
  r->has_result = true;
  FILL(r->result, '2');
  FILL(r->note, 'n');
  r->rows_count = sizeof(r->rows) / sizeof(r->rows[0]);
  assert_int_equal(r->rows_count, 4);
  for (i = 0; i < r->rows_count; i++)
    {
      fill_row(&r->rows[i], i);
    }

  FILL(r->hint, 'h');
  r->keys_count = sizeof(r->keys) / sizeof(r->keys[0]);
  assert_int_equal(r->keys_count, 8);
  for (i = 0; i < r->keys_count; i++)
    {
      FILL(r->keys[i].label, 'k');
      r->keys[i].enter = true;
      FILL(r->keys[i].printed, '*');
    }

  FILL(r->tag, 't');
  r->group = true;
  r->hold_count = sizeof(r->hold) / sizeof(r->hold[0]);
  assert_int_equal(r->hold_count, 4);
  for (i = 0; i < r->hold_count; i++)
    {
      r->hold[i] = 0xffffffff;
    }
}

static void test_readout_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_update_request_t up;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  fill_readout(&in.content.readout);
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);

  memset(&up, 0, sizeof(up));
  up.screen = 0xffffffff;
  up.now = true;
  up.quiet = true;
  up.which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  fill_readout(&up.change.readout);

  /* nanopb packs hold's four ids under one tag, where its size counts a
   * tag for each: 2 bytes fewer than it allows
   */

  assert_int_equal(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) + 2,
                   PNUT_UI_UPDATE_REQUEST_SIZE);
  assert_true(PNUT_UI_UPDATE_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);
}

/****************************************************************************
 * Name: test_detail_fits
 *
 * Description:
 *   A Detail's Show at every limit, twelve items, fits; so does one of
 *   twelve levels, and an Update of an item; so do Confirm, Empty and
 *   Busy.
 ****************************************************************************/

static void test_detail_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_update_request_t up;
  int i;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);

  in.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  in.content.detail.items_count = 12;
  assert_int_equal(sizeof(in.content.detail.items) /
                   sizeof(in.content.detail.items[0]), 12);
  for (i = 0; i < 12; i++)
    {
      in.content.detail.items[i].id = 0xffffffff - i;
      FILL(in.content.detail.items[i].label, 'l');
      in.content.detail.items[i].which_value = PNUT_UI_ITEM_TEXT_TAG;
      FILL(in.content.detail.items[i].value.text, 'v');
      FILL(in.content.detail.items[i].icon, 'i');
    }

  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);

  for (i = 0; i < 12; i++)
    {
      in.content.detail.items[i].which_value = PNUT_UI_ITEM_LEVEL_TAG;
      in.content.detail.items[i].value.level.value = 0xffffffff;
      in.content.detail.items[i].value.level.max = 0xffffffff;
    }

  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);

  memset(&up, 0, sizeof(up));
  up.screen = 0xffffffff;
  up.which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
  up.change.item = in.content.detail.items[0];
  up.change.item.which_value = PNUT_UI_ITEM_TEXT_TAG;
  FILL(up.change.item.value.text, 'v');
  up.now = true;
  up.quiet = true;
  assert_true(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) <=
              PNUT_UI_UPDATE_REQUEST_SIZE);

  memset(&in.content, 0, sizeof(in.content));
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  FILL(in.content.confirm.question, 'q');
  FILL(in.content.confirm.detail, 'd');
  FILL(in.content.confirm.confirm, 'c');
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);

  memset(&in.content, 0, sizeof(in.content));
  in.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  FILL(in.content.empty.heading, 'h');
  FILL(in.content.empty.text, 't');
  FILL(in.content.empty.icon, 'i');
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);

  memset(&in.content, 0, sizeof(in.content));
  in.which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
  FILL(in.content.busy.heading, 'h');
  FILL(in.content.busy.text, 't');
  in.content.busy.cancel = true;
  in.content.busy.has_progress = true;
  in.content.busy.progress = 100;
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);
}

/****************************************************************************
 * Name: test_chart_fits
 *
 * Description:
 *   A full Detail, twelve items under a headline and a chart, each at its
 *   limits (48 points of a line and of bars, the most a value takes; three
 *   notes for each of two windows; a zone's name), in a Show with every
 *   option, view and the header's tag, fits one message (RFC 0037, about
 *   3.9 KB); so do the chart's Update and the headline's.  An offset in
 *   the zone's place comes back as it went, UTC's 0 too, which is not the
 *   phone's own clock.
 ****************************************************************************/

static void fill_series(FAR pnut_ui_series_t *s)
{
  int i;

  s->values_count = sizeof(s->values) / sizeof(s->values[0]);
  assert_int_equal(s->values_count, 48);
  for (i = 0; i < s->values_count; i++)
    {
      s->values[i] = -999999999;          /* The most an app may give */
    }

  s->decimals = 0xffffffff;
  FILL(s->unit, 'u');
}

static void fill_chart(FAR pnut_ui_chart_t *c)
{
  FAR pnut_ui_chart_notes_t *g;
  int i;
  int j;

  c->id = 0xffffffff;
  c->start = INT64_MIN;
  c->step = 0xffffffff;
  c->has_line = true;
  fill_series(&c->line);
  c->has_bars = true;
  fill_series(&c->bars);
  c->window = 0xffffffff;
  c->shown = 0xffffffff;
  c->label_every = 0xffffffff;
  FILL(c->source, 's');
  c->which_clock = PNUT_UI_CHART_ZONE_TAG;
  FILL(c->clock.zone, 'z');
  c->notes_count = sizeof(c->notes) / sizeof(c->notes[0]);
  assert_int_equal(c->notes_count, 2);
  for (i = 0; i < c->notes_count; i++)
    {
      g = &c->notes[i];
      g->window = 0xffffffff;
      g->notes_count = sizeof(g->notes) / sizeof(g->notes[0]);
      assert_int_equal(g->notes_count, 3);
      for (j = 0; j < g->notes_count; j++)
        {
          FILL(g->notes[j].label, 'l');
          FILL(g->notes[j].value, 'v');
        }
    }
}

static void fill_headline(FAR pnut_ui_headline_t *h)
{
  int i;

  FILL(h->icon, 'i');
  h->which_value = PNUT_UI_HEADLINE_TEXT_TAG;
  FILL(h->value.text, 't');
  FILL(h->bold, 'b');
  h->lines_count = sizeof(h->lines) / sizeof(h->lines[0]);
  assert_int_equal(h->lines_count, 3);
  for (i = 0; i < h->lines_count; i++)
    {
      FILL(h->lines[i], 'l');
    }
}

/* A chart's offset, encoded and decoded */

static void clock_back(int32_t offset)
{
  static uint8_t buf[PNUT_UI_CHART_SIZE];
  static pnut_ui_chart_t in;
  static pnut_ui_chart_t out;
  pb_ostream_t to = pb_ostream_from_buffer(buf, sizeof(buf));
  pb_istream_t from;

  memset(&in, 0, sizeof(in));
  memset(&out, 0, sizeof(out));
  in.which_clock = PNUT_UI_CHART_UTC_OFFSET_TAG;
  in.clock.utc_offset = offset;
  assert_true(pb_encode(&to, PNUT_UI_CHART_FIELDS, &in));
  from = pb_istream_from_buffer(buf, to.bytes_written);
  assert_true(pb_decode(&from, PNUT_UI_CHART_FIELDS, &out));
  assert_int_equal(out.which_clock, PNUT_UI_CHART_UTC_OFFSET_TAG);
  assert_int_equal(out.clock.utc_offset, offset);
}

static void test_chart_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_update_request_t up;
  FAR pnut_ui_detail_t *d = &in.content.detail;
  size_t show;
  int i;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);
  in.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  d->has_headline = true;
  fill_headline(&d->headline);
  d->has_chart = true;
  fill_chart(&d->chart);
  d->items_count = 12;
  for (i = 0; i < 12; i++)
    {
      d->items[i].id = 0xffffffff - i;
      FILL(d->items[i].label, 'l');
      d->items[i].which_value = PNUT_UI_ITEM_TEXT_TAG;
      FILL(d->items[i].value.text, 'v');
      FILL(d->items[i].icon, 'i');
    }

  assert_int_equal(encoded(PNUT_UI_HEADLINE_FIELDS, &d->headline),
                   PNUT_UI_HEADLINE_SIZE);

  /* nanopb packs a series' values under one tag, 3 bytes with its length,
   * where its size counts a tag for each: 45 fewer in each series
   */

  assert_int_equal(encoded(PNUT_UI_CHART_FIELDS, &d->chart),
                   PNUT_UI_CHART_SIZE - 2 * (48 - 3));
  assert_int_equal(encoded(PNUT_UI_DETAIL_FIELDS, d),
                   PNUT_UI_DETAIL_SIZE - 2 * (48 - 3));

  /* Every bound of nanopb's, and so any Detail, fits; the largest Show is
   * still a Conversation's, though nanopb's count of a Detail is over it
   */

  show = encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in);
  assert_int_equal(show, PNUT_UI_SHOW_REQUEST_SIZE - 2 * (48 - 3));
  assert_true(PNUT_UI_DETAIL_SIZE - 2 * (48 - 3) <
              PNUT_UI_CONVERSATION_SIZE);
  assert_true(PNUT_UI_SHOW_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  memset(&up, 0, sizeof(up));
  up.screen = 0xffffffff;
  up.now = true;
  up.quiet = true;
  up.which_change = PNUT_UI_UPDATE_REQUEST_CHART_TAG;
  up.change.chart = d->chart;
  assert_true(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) <=
              PNUT_UI_UPDATE_REQUEST_SIZE);

  up.which_change = PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG;
  memset(&up.change, 0, sizeof(up.change));
  up.change.headline = d->headline;
  assert_true(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) <=
              PNUT_UI_UPDATE_REQUEST_SIZE);

  clock_back(0);
  clock_back(20700);
  clock_back(-34200);
}

/****************************************************************************
 * Name: test_chart_level5
 *
 * Description:
 *   What a system UI of catalogue level 5 reads of a Detail with a
 *   headline and a chart, by the Detail it knew: the items alone, the
 *   rest skipped (RFC 0037, Versions).  test_ui_chart.c has the system UI
 *   itself meet a block newer than it.
 ****************************************************************************/

typedef struct
{
  pb_size_t items_count;
  pnut_ui_item_t items[12];
} level5_detail_t;

#define LEVEL5_DETAIL_FIELDLIST(X, a) \
  X(a, STATIC, REPEATED, MESSAGE, items, 1)
#define LEVEL5_DETAIL_CALLBACK NULL
#define LEVEL5_DETAIL_DEFAULT NULL
#define level5_detail_t_items_MSGTYPE pnut_ui_item_t

PB_BIND(LEVEL5_DETAIL, level5_detail_t, 2)

static void test_chart_level5(void **state)
{
  static uint8_t buf[PNUT_MSG_PAYLOAD_MAX];
  static pnut_ui_detail_t in;
  static level5_detail_t out;
  pb_ostream_t to = pb_ostream_from_buffer(buf, sizeof(buf));
  pb_istream_t from;
  int i;

  memset(&in, 0, sizeof(in));
  in.has_headline = true;
  fill_headline(&in.headline);
  in.has_chart = true;
  fill_chart(&in.chart);
  in.items_count = 2;
  for (i = 0; i < 2; i++)
    {
      in.items[i].id = i + 1;
      in.items[i].which_value = PNUT_UI_ITEM_TEXT_TAG;
      strcpy(in.items[i].value.text, i == 0 ? "First" : "Second");
    }

  assert_true(pb_encode(&to, PNUT_UI_DETAIL_FIELDS, &in));
  from = pb_istream_from_buffer(buf, to.bytes_written);
  assert_true(pb_decode(&from, &level5_detail_t_msg, &out));
  assert_int_equal(out.items_count, 2);
  assert_int_equal(out.items[1].id, 2);
  assert_string_equal(out.items[1].value.text, "Second");
}

/****************************************************************************
 * Name: test_editor_fits
 *
 * Description:
 *   The Editor's Show at every limit stays under the Conversation's (it
 *   carries no text), and so do the events; a chunk of its text, 3 KB,
 *   fits one message down (Text) and up (ReadText's answer).
 ****************************************************************************/

static void test_editor_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_text_request_t text;
  static pnut_ui_text_chunk_t chunk;
  static pnut_ui_update_request_t up;
  static pnut_ui_event_t ev;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);
  in.which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in.content.editor.size = 0xffffffff;
  in.content.editor.read_only = true;
  FILL(in.content.editor.line, 'l');
  FILL(in.content.editor.placeholder, 'p');
  in.content.editor.has_cursor = true;
  in.content.editor.cursor = 0xffffffff;
  in.content.editor.required = true;
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);
  assert_true(PNUT_UI_EDITOR_SIZE < PNUT_UI_CONVERSATION_SIZE);

  memset(&up, 0, sizeof(up));
  up.screen = 0xffffffff;
  up.which_change = PNUT_UI_UPDATE_REQUEST_LINE_TAG;
  FILL(up.change.line, 'l');
  up.now = true;
  up.quiet = true;
  assert_true(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) <=
              PNUT_UI_UPDATE_REQUEST_SIZE);

  memset(&text, 0, sizeof(text));
  text.screen = 0xffffffff;
  text.offset = 0xffffffff;
  assert_int_equal(sizeof(text.text.bytes), 3072);
  text.text.size = sizeof(text.text.bytes);
  memset(text.text.bytes, 0xff, sizeof(text.text.bytes));
  assert_int_equal(encoded(PNUT_UI_TEXT_REQUEST_FIELDS, &text),
                   PNUT_UI_TEXT_REQUEST_SIZE);
  assert_true(PNUT_UI_TEXT_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  memset(&chunk, 0, sizeof(chunk));
  chunk.size = 0xffffffff;
  chunk.text.size = sizeof(chunk.text.bytes);
  memset(chunk.text.bytes, 0xff, sizeof(chunk.text.bytes));
  assert_int_equal(encoded(PNUT_UI_TEXT_CHUNK_FIELDS, &chunk),
                   PNUT_UI_TEXT_CHUNK_SIZE);
  assert_true(PNUT_UI_TEXT_CHUNK_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  /* The events stay small: Edited carries no text */

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_EDITED_TAG;
  ev.kind.edited.screen = 0xffffffff;
  ev.kind.edited.serial = 0xffffffff;
  ev.kind.edited.size = 0xffffffff;
  ev.kind.edited.why = PNUT_UI_EDITED_WHY_LEAVING;
  ev.kind.edited.edited = true;
  ev.kind.edited.cursor = 0xffffffff;
  assert_true(encoded(PNUT_UI_EVENT_FIELDS, &ev) <= PNUT_UI_EVENT_SIZE);
  assert_true(PNUT_UI_EDITED_SIZE < PNUT_UI_TEXT_SIZE);
}

/****************************************************************************
 * Name: test_month_fits
 *
 * Description:
 *   A Month's Show at every limit, every day marked and four events, and
 *   its Update, fit one message, under the Conversation's bound; a day
 *   told (DAY_FOCUSED) adds nothing to an event's size.
 ****************************************************************************/

static void test_month_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_update_request_t up;
  static pnut_ui_event_t ev;
  FAR pnut_ui_month_t *m = &in.content.month;
  int i;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);
  in.which_content = PNUT_UI_SHOW_REQUEST_MONTH_TAG;
  m->has_focus = true;
  m->focus.year = 0xffffffff;
  m->focus.month = 0xffffffff;
  m->focus.day = 0xffffffff;
  m->days_count = sizeof(m->days) / sizeof(m->days[0]);
  assert_int_equal(m->days_count, 31);
  for (i = 0; i < m->days_count; i++)
    {
      m->days[i].day = 0xffffffff;
      m->days[i].dots = 0xffffffff;
      m->days[i].bar = PNUT_UI_MONTH_DAY_BAR_LAST;
    }

  m->events_count = sizeof(m->events) / sizeof(m->events[0]);
  for (i = 0; i < m->events_count; i++)
    {
      m->events[i].id = 0xffffffff;
      m->events[i].all_day = true;
      m->events[i].start = 0xffffffff;
      m->events[i].has_end = true;
      m->events[i].end = 0xffffffff;
      FILL(m->events[i].title, 't');
      FILL(m->events[i].detail, 'd');
      FILL(m->events[i].value, 'v');
    }

  m->more = 0xffffffff;
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);
  assert_true(PNUT_UI_MONTH_SIZE < PNUT_UI_CONVERSATION_SIZE);

  memset(&up, 0, sizeof(up));
  up.screen = 0xffffffff;
  up.which_change = PNUT_UI_UPDATE_REQUEST_MONTH_TAG;
  up.change.month = *m;
  up.now = true;
  up.quiet = true;
  assert_true(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) <=
              PNUT_UI_UPDATE_REQUEST_SIZE);
  assert_true(PNUT_UI_UPDATE_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 0xffffffff;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_DAY_FOCUSED;
  ev.kind.input.which_value = PNUT_UI_INPUT_DAY_TAG;
  ev.kind.input.value.day.year = 0xffffffff;
  ev.kind.input.value.day.month = 0xffffffff;
  ev.kind.input.value.day.day = 0xffffffff;
  assert_true(encoded(PNUT_UI_EVENT_FIELDS, &ev) <= PNUT_UI_EVENT_SIZE);
}

/****************************************************************************
 * Name: test_event_roundtrip
 *
 * Description:
 *   Each kind of event decodes as it was encoded.
 ****************************************************************************/

static void roundtrip(FAR const pnut_ui_event_t *ev)
{
  static uint8_t buf[PNUT_MSG_PAYLOAD_MAX];
  pnut_ui_event_t back;
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  pb_istream_t in;

  assert_true(pb_encode(&out, PNUT_UI_EVENT_FIELDS, ev));
  in = pb_istream_from_buffer(buf, out.bytes_written);
  memset(&back, 0, sizeof(back));
  assert_true(pb_decode(&in, PNUT_UI_EVENT_FIELDS, &back));
  assert_memory_equal(&back, ev, sizeof(back));
}

static void test_event_roundtrip(void **state)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 1;
  ev.kind.welcome.icon_set = 1;
  ev.kind.welcome.display = PNUT_UI_WELCOME_DISPLAY_EPAPER;
  ev.kind.welcome.rows_per_page = 20;
  ev.kind.welcome.rows_kept = 200;
  ev.kind.welcome.languages_count = 1;
  strcpy(ev.kind.welcome.languages[0], "en");
  ev.kind.welcome.clock24 = true;
  ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_OPENED;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 7;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_OPTION_CHOSEN;
  ev.kind.input.row = 3;
  ev.kind.input.option = 4;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = 7;
  ev.kind.page.first = 20;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_STOP_TAG;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 5;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_BACK;
  ev.kind.input.edited = true;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_EDITED_TAG;
  ev.kind.edited.screen = 5;
  ev.kind.edited.serial = 9;
  ev.kind.edited.size = 32768;
  ev.kind.edited.why = PNUT_UI_EDITED_WHY_DONE;
  ev.kind.edited.edited = true;
  ev.kind.edited.cursor = 100;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = 5;
  ev.kind.text.row = 2;
  strcpy(ev.kind.text.text, "jazz");
  ev.kind.text.submitted = true;
  roundtrip(&ev);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 7;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  ev.kind.input.row = 2;
  ev.kind.input.which_value = PNUT_UI_INPUT_NUMBER_TAG;
  ev.kind.input.value.number = 20;
  roundtrip(&ev);
}

/****************************************************************************
 * Name: test_grid_fits
 *
 * Description:
 *   A Grid's Show at every limit, 64 cells of 4 characters of 4 bytes and
 *   the status line, and its Update, fit one message, under the
 *   Conversation's bound; a move told (MOVE, its direction) adds nothing to
 *   an event's size, and comes back as it went.
 ****************************************************************************/

static void test_grid_fits(void **state)
{
  static pnut_ui_show_request_t in;
  static pnut_ui_update_request_t up;
  static pnut_ui_event_t ev;
  FAR pnut_ui_grid_t *g = &in.content.grid;
  int i;

  memset(&in, 0, sizeof(in));
  fill_screen(&in);
  in.which_content = PNUT_UI_SHOW_REQUEST_GRID_TAG;
  g->rows = 0xffffffff;
  g->columns = 0xffffffff;
  g->cells_count = sizeof(g->cells) / sizeof(g->cells[0]);
  assert_int_equal(g->cells_count, 64);
  for (i = 0; i < g->cells_count; i++)
    {
      FILL(g->cells[i].text, 'c');
      g->cells[i].style = PNUT_UI_GRID_CELL_STYLE_INVERTED;
    }

  FILL(g->status, 's');
  assert_true(encoded(PNUT_UI_SHOW_REQUEST_FIELDS, &in) <=
              PNUT_UI_SHOW_REQUEST_SIZE);
  assert_true(PNUT_UI_GRID_SIZE < PNUT_UI_CONVERSATION_SIZE);

  memset(&up, 0, sizeof(up));
  up.screen = 0xffffffff;
  up.which_change = PNUT_UI_UPDATE_REQUEST_GRID_TAG;
  up.change.grid = *g;
  up.now = true;
  up.quiet = true;
  assert_true(encoded(PNUT_UI_UPDATE_REQUEST_FIELDS, &up) <=
              PNUT_UI_UPDATE_REQUEST_SIZE);
  assert_true(PNUT_UI_UPDATE_REQUEST_SIZE <= PNUT_MSG_PAYLOAD_MAX);

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 0xffffffff;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_MOVE;
  ev.kind.input.which_value = PNUT_UI_INPUT_DIRECTION_TAG;
  ev.kind.input.value.direction = PNUT_UI_INPUT_DIRECTION_RIGHT;
  assert_true(encoded(PNUT_UI_EVENT_FIELDS, &ev) <= PNUT_UI_EVENT_SIZE);
  roundtrip(&ev);
}

/****************************************************************************
 * Name: test_manifest_fits
 *
 * Description:
 *   A manifest at every limit fits the most nanopb gives, which is under
 *   the 2 KB the system UI reads (1 KB until notification channels came).
 ****************************************************************************/

static void test_manifest_fits(void **state)
{
  pnut_app_manifest_t m;
  int i;

  memset(&m, 0, sizeof(m));
  FILL(m.icon, 'i');
  FILL(m.name, 'n');
  m.templates_count = sizeof(m.templates) / sizeof(m.templates[0]);
  for (i = 0; i < m.templates_count; i++)
    {
      m.templates[i] = PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY;
    }

  m.channels_count = sizeof(m.channels) / sizeof(m.channels[0]);
  for (i = 0; i < m.channels_count; i++)
    {
      FILL(m.channels[i].id, 'c');
      FILL(m.channels[i].name, 'n');
      FILL(m.channels[i].description, 'd');
      m.channels[i].level =
        PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT;
    }

  /* nanopb's bound counts the packed templates' varints at their widest */

  assert_true(encoded(PNUT_APP_MANIFEST_FIELDS, &m) <=
              PNUT_APP_MANIFEST_SIZE);
  assert_true(PNUT_APP_MANIFEST_SIZE <= MANIFEST_SIZE_MAX);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_show_fits),
    cmocka_unit_test(test_conversation_fits),
    cmocka_unit_test(test_rows_fits),
    cmocka_unit_test(test_detail_fits),
    cmocka_unit_test(test_chart_fits),
    cmocka_unit_test(test_chart_level5),
    cmocka_unit_test(test_editor_fits),
    cmocka_unit_test(test_readout_fits),
    cmocka_unit_test(test_month_fits),
    cmocka_unit_test(test_grid_fits),
    cmocka_unit_test(test_event_roundtrip),
    cmocka_unit_test(test_manifest_fits),
  };

  return cmocka_run_group_tests_name("ui_proto", tests, NULL, NULL);
}
