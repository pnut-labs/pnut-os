/****************************************************************************
 * pnut-os/tests/unit/test_phoneapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Phone and Contacts app (RFC 0037, RFC 0038) against a fake system
 * UI, a fake Contacts and a fake Telephony: what it shows, saves, deletes
 * and asks to call for what the owner does.  Nothing here reaches a
 * modem: a call, an emergency number's too, goes to the fake Telephony on
 * the test's own socket.
 * Made-up contacts and numbers only.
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

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_CONTACTS 40
#define FAKE_CALLS    40
#define FAKE_UPDATES  16
#define FAKE_SHOWS    32
#define NOW           1790078820  /* 2026-09-22 14:07 in Warsaw */
#define WARSAW        "CET-1CEST,M3.5.0,M10.5.0/3"

/* Made-up nodes' keys, as Contacts keeps them, and one as it is shown */

#define OTHER         "org.example.mesh"
#define KEY_MAMA \
  "7f3a0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"
#define KEY_ROWAN \
  "c3d40123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"
#define KEY_ILSE \
  "5c1e0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"
#define ROWAN_SPACED \
  "C3D4 0123 4567 89AB CDEF 0123 4567 89AB " \
  "CDEF 0123 4567 89AB CDEF 0123 4567 89AB"
#define ROWAN_SHORT   "C3D4 0123 \xe2\x80\xa6 89AB"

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

static char g_dir[] = "/tmp/pnut-phoneapp-XXXXXX";
static FAR struct pnut_loop_s *g_loop;
static struct phoneapp_s *g_app;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static int g_reason;
static char g_view[17];
static pnut_ui_welcome_token_t g_token;
static uint32_t g_action_call;            /* NOTIFIED's */
static pnut_ui_show_request_t g_shows[FAKE_SHOWS];
static int g_nshows;
static pnut_ui_show_request_t g_show;     /* The last Show */
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static pnut_ui_resume_request_t g_resume;
static int g_resumes;
static char g_written[600];               /* An Editor's text written down */
static size_t g_written_len;
static char g_sent_up[600];               /* What an Edited told of */
static uint32_t g_serial;                 /* ... under this serial */
static int g_leaves;
static int g_leave_puts;                  /* Puts asked before Leave */
static int g_stop_shows;                  /* Shows before Stop */

/* The fake Contacts: its contacts in the list's order, its calls newest
 * first, what the app asked
 */

static struct pnut_contacts_server_s g_contacts;
static pnut_contacts_contact_t g_book[FAKE_CONTACTS];
static int g_nbook;
static uint32_t g_next_id;
static int g_lists;
static int g_gets;
static pnut_contacts_contact_t g_put;
static int g_puts;
static int g_put_fail;                    /* The next Put's error code */
static int g_put_status;
static uint32_t g_deleted;
static int g_deletes;
static pnut_contacts_call_t g_calls[FAKE_CALLS];
static int g_ncalls;
static pnut_contacts_calls_request_t g_calls_in;
static char g_calls_number[33];           /* The last asked by number */
static pnut_contacts_forget_request_t g_forget;
static int g_forgets;
static FAR struct pnut_publisher_s *g_change;
static FAR struct pnut_publisher_s *g_time;

/* The fake Telephony: the numbers it was asked to call, the hang-ups;
 * while g_in_call, a call is refused IN_CALL; its topics
 */

static struct pnut_telephony_server_s g_tel;
static char g_dialed[33];
static int g_dials;
static int g_dial_fail;                   /* The next Dial's error */
static int g_hang_ups;
static int g_hang_up_fail;                /* The next hang-up's error */
static bool g_in_call;

/* The events the fake system UI sends are from the developer shell's keys
 * (by_hand false), not a person's
 */

static bool g_injected;
static bool g_no_contacts;                /* Contacts not served */
static int g_matches;                     /* MatchParts asked */
static FAR struct pnut_publisher_s *g_info;
static FAR struct pnut_publisher_s *g_call;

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
  ev.kind.welcome.level = 3;
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  strcpy(ev.kind.welcome.view, g_view);
  if (g_reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
    {
      strcpy(ev.kind.welcome.action, "recent");
      memcpy(ev.kind.welcome.action_data.bytes, &g_action_call, 4);
      ev.kind.welcome.action_data.size = 4;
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
  g_show = *in;
  if (g_nshows < FAKE_SHOWS)
    {
      g_shows[g_nshows] = *in;
    }

  g_nshows++;
  g_written_len = 0;
  g_written[0]  = '\0';
  ui_ok(req, pnut_ui_show_reply);
}

/* An Editor's text, down in chunks and read back */

static void ui_text(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_text_request_t *in, FAR void *arg)
{
  assert_int_equal(in->screen, g_show.screen);
  assert_int_equal(in->offset, g_written_len);
  assert_true(g_written_len + in->text.size < sizeof(g_written));
  memcpy(&g_written[g_written_len], in->text.bytes, in->text.size);
  g_written_len += in->text.size;
  g_written[g_written_len] = '\0';
  ui_ok(req, pnut_ui_text_reply);
}

static void ui_read_text(FAR struct pnut_ui_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_ui_read_text_request_t *in,
                         FAR void *arg)
{
  static pnut_ui_text_chunk_t out;

  if (in->serial != g_serial)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_NOTFOUND, 0, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  out.size = strlen(g_sent_up);
  out.text.size = out.size - in->offset;
  memcpy(out.text.bytes, &g_sent_up[in->offset], out.text.size);
  pnut_ui_read_text_reply(server, req, PNUT_STATUS_OK, &out);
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
  g_leave_puts = g_puts;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open      = ui_open,
  .show      = ui_show,
  .update    = ui_update,
  .rows      = ui_rows,
  .leave     = ui_leave,
  .resume    = ui_resume,
  .text      = ui_text,
  .read_text = ui_read_text,
};

/* The fake Contacts */

static int book_find(uint32_t id)
{
  int i;

  for (i = 0; i < g_nbook; i++)
    {
      if (g_book[i].id == id)
        {
          return i;
        }
    }

  return -1;
}

static void book_name(FAR const pnut_contacts_contact_t *c, FAR char *out,
                      size_t size)
{
  phoneapp_name(c, out, size);
}

static FAR pnut_contacts_contact_t *add_contact(FAR const char *first,
                                                FAR const char *last,
                                                FAR const char *number)
{
  FAR pnut_contacts_contact_t *c = &g_book[g_nbook++];

  memset(c, 0, sizeof(*c));
  c->id = ++g_next_id;
  strcpy(c->first, first);
  strcpy(c->last, last);
  if (number != NULL)
    {
      strcpy(c->numbers[0].number, number);
      c->numbers_count = 1;
    }

  c->revision = 1000;
  return c;
}

static void contacts_list(FAR struct pnut_contacts_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_contacts_list_request_t *in,
                          FAR void *arg)
{
  pnut_contacts_page_t out;
  FAR pnut_contacts_row_t *r;
  FAR pnut_contacts_contact_t *c;
  int i = in->after == 0 ? 0 : book_find(in->after) + 1;

  g_lists++;
  memset(&out, 0, sizeof(out));
  for (; i < g_nbook && out.rows_count < 16; i++)
    {
      c = &g_book[i];
      r = &out.rows[out.rows_count++];
      r->id = c->id;
      r->favourite = c->favourite;
      r->nodes = c->nodes_count;
      book_name(c, r->name, sizeof(r->name));
      if (c->numbers_count > 0)
        {
          strcpy(r->number, c->numbers[c->default_number].number);
        }
    }

  out.more  = i < g_nbook;
  out.count = g_nbook;
  pnut_contacts_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void contacts_get(FAR struct pnut_contacts_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_contacts_get_request_t *in,
                         FAR void *arg)
{
  int i = book_find(in->id);

  g_gets++;
  if (i < 0)
    {
      pnut_contacts_fail(server, req, PNUT_STATUS_NOTFOUND,
                         PNUT_CONTACTS_ERROR_CODE_NOT_FOUND, NULL);
      return;
    }

  pnut_contacts_get_reply(server, req, PNUT_STATUS_OK, &g_book[i]);
}

static void contacts_put(FAR struct pnut_contacts_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_contacts_contact_t *in,
                         FAR void *arg)
{
  pnut_contacts_put_t out;
  int i;

  g_put = *in;
  g_puts++;
  if (g_put_fail != 0)
    {
      pnut_contacts_fail(server, req, g_put_status, g_put_fail, NULL);
      g_put_fail = 0;
      return;
    }

  memset(&out, 0, sizeof(out));
  if (in->id == 0)
    {
      i = g_nbook++;
      g_book[i] = *in;
      g_book[i].id = ++g_next_id;
      g_book[i].revision = 2000;
    }
  else
    {
      i = book_find(in->id);
      assert_true(i >= 0);
      if (g_book[i].revision != in->revision)
        {
          pnut_contacts_fail(server, req, PNUT_STATUS_INVALID,
                             PNUT_CONTACTS_ERROR_CODE_CHANGED, NULL);
          return;
        }

      g_book[i] = *in;
      g_book[i].revision++;
    }

  out.id = g_book[i].id;
  out.revision = g_book[i].revision;
  pnut_contacts_put_reply(server, req, PNUT_STATUS_OK, &out);
}

static void contacts_delete(FAR struct pnut_contacts_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_contacts_delete_request_t *in,
                            FAR void *arg)
{
  pnut_contacts_reply_t out;
  int i = book_find(in->id);

  g_deleted = in->id;
  g_deletes++;
  if (i >= 0)
    {
      memmove(&g_book[i], &g_book[i + 1],
              (g_nbook - i - 1) * sizeof(g_book[0]));
      g_nbook--;
    }

  memset(&out, 0, sizeof(out));
  pnut_contacts_delete_reply(server, req, PNUT_STATUS_OK, &out);
}

static void contacts_calls(FAR struct pnut_contacts_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_contacts_calls_request_t *in,
                           FAR void *arg)
{
  pnut_contacts_calls_t out;
  FAR const pnut_contacts_call_t *c;
  bool started = in->after == 0;
  int i;

  g_calls_in = *in;
  if (in->number[0] != '\0')
    {
      strcpy(g_calls_number, in->number);
    }

  memset(&out, 0, sizeof(out));
  for (i = 0; i < g_ncalls; i++)
    {
      c = &g_calls[i];
      if (!started)
        {
          started = c->id == in->after;
          continue;
        }

      if ((in->number[0] != '\0' && strcmp(c->number, in->number) != 0) ||
          (in->hidden && c->number[0] != '\0'))
        {
          continue;
        }

      if (out.calls_count == 8)
        {
          out.more = true;
          break;
        }

      out.calls[out.calls_count++] = *c;
    }

  pnut_contacts_calls_reply(server, req, PNUT_STATUS_OK, &out);
}

static void contacts_forget(FAR struct pnut_contacts_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_contacts_forget_request_t *in,
                            FAR void *arg)
{
  pnut_contacts_reply_t out;
  int i;

  g_forget = *in;
  g_forgets++;
  for (i = 0; i < g_ncalls; i++)
    {
      if (in->all || g_calls[i].id == in->call)
        {
          memmove(&g_calls[i], &g_calls[i + 1],
                  (g_ncalls - i - 1) * sizeof(g_calls[0]));
          g_ncalls--;
          i--;
        }
    }

  memset(&out, 0, sizeof(out));
  pnut_contacts_forget_call_reply(server, req, PNUT_STATUS_OK, &out);
}

/* Whether a number's digits hold these digits */

static bool holds_digits(FAR const char *number, FAR const char *typed)
{
  char a[40];
  char b[40];
  size_t n = 0;
  size_t m = 0;

  for (; *number != '\0' && n + 1 < sizeof(a); number++)
    {
      if (*number >= '0' && *number <= '9')
        {
          a[n++] = *number;
        }
    }

  for (; *typed != '\0' && m + 1 < sizeof(b); typed++)
    {
      if (*typed >= '0' && *typed <= '9')
        {
          b[m++] = *typed;
        }
    }

  a[n] = '\0';
  b[m] = '\0';
  return m > 0 && strstr(a, b) != NULL;
}

static void contacts_match_part(FAR struct pnut_contacts_server_s *server,
                                FAR const struct pnut_request_s *req,
                                FAR const pnut_contacts_match_part_request_t
                                *in, FAR void *arg)
{
  pnut_contacts_page_t out;
  FAR pnut_contacts_row_t *r;
  FAR pnut_contacts_contact_t *c;
  int i;
  int j;

  g_matches++;
  memset(&out, 0, sizeof(out));
  for (i = 0; i < g_nbook && out.rows_count < 16; i++)
    {
      c = &g_book[i];
      for (j = 0; j < c->numbers_count; j++)
        {
          if (holds_digits(c->numbers[j].number, in->digits))
            {
              r = &out.rows[out.rows_count++];
              r->id = c->id;
              book_name(c, r->name, sizeof(r->name));
              strcpy(r->number, c->numbers[j].number);
              break;
            }
        }
    }

  out.count = out.rows_count;
  pnut_contacts_match_part_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_contacts_handlers_s g_contacts_handlers =
{
  .list        = contacts_list,
  .get         = contacts_get,
  .put         = contacts_put,
  .delete      = contacts_delete,
  .calls       = contacts_calls,
  .forget_call = contacts_forget,
  .match_part  = contacts_match_part,
};

/* A call of the history: newest first as added */

static FAR pnut_contacts_call_t *add_call(FAR const char *number,
                                          uint32_t contact,
                                          FAR const char *name, int dir,
                                          int result, uint32_t seconds,
                                          int64_t began)
{
  FAR pnut_contacts_call_t *c = &g_calls[g_ncalls++];

  memset(c, 0, sizeof(*c));
  c->id = 100 + g_ncalls;
  strcpy(c->number, number);
  c->contact = contact;
  strcpy(c->name, name);
  c->direction = dir;
  c->result = result;
  c->seconds = seconds;
  c->began = began;
  return c;
}

/* The fake Telephony: a call asked, never placed; refused as Telephony
 * refuses one (telephony.c's tel_call_fail)
 */

static int tel_status(int code)
{
  switch (code)
    {
      case PNUT_TELEPHONY_ERROR_CODE_NO_MODEM:
        return PNUT_STATUS_UNAVAILABLE;

      case PNUT_TELEPHONY_ERROR_CODE_NO_CALL:
        return PNUT_STATUS_NOTFOUND;

      default:
        return PNUT_STATUS_BUSY;
    }
}

static void tel_dial(FAR struct pnut_telephony_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_telephony_dial_request_t *in,
                     FAR void *arg)
{
  pnut_telephony_call_reply_t out;

  strlcpy(g_dialed, in->number, sizeof(g_dialed));
  g_dials++;
  if (g_dial_fail != 0)
    {
      pnut_telephony_fail(server, req, tel_status(g_dial_fail),
                          g_dial_fail, NULL);
      g_dial_fail = 0;
      return;
    }

  if (g_in_call)
    {
      pnut_telephony_fail(server, req, PNUT_STATUS_BUSY,
                          PNUT_TELEPHONY_ERROR_CODE_IN_CALL, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  out.id = 1;
  pnut_telephony_dial_reply(server, req, PNUT_STATUS_OK, &out);
}

static void tel_hang_up(FAR struct pnut_telephony_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_telephony_call_request_t *in,
                        FAR void *arg)
{
  pnut_telephony_reply_t out;

  g_hang_ups++;
  if (g_hang_up_fail != 0)
    {
      /* NO_CALL: over already; another refusal leaves the call there */

      g_in_call = g_in_call &&
                  g_hang_up_fail != PNUT_TELEPHONY_ERROR_CODE_NO_CALL;
      pnut_telephony_fail(server, req, tel_status(g_hang_up_fail),
                          g_hang_up_fail, NULL);
      g_hang_up_fail = 0;
      return;
    }

  g_in_call = false;                      /* Ended */
  memset(&out, 0, sizeof(out));
  pnut_telephony_hang_up_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_telephony_handlers_s g_tel_handlers =
{
  .dial    = tel_dial,
  .hang_up = tel_hang_up,
};

/* Telephony's topics: its state; the call under way, or the last */

static void publish_info(int modem, int sim, int reg, int reason)
{
  pnut_telephony_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.modem = modem;
  msg.sim = sim;
  msg.registration = reg;
  msg.reason = reason;
  assert_int_equal(pnut_telephony_info_publish(g_info, &msg), 0);
}

static void publish_call(uint32_t id, int state)
{
  pnut_telephony_call_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.id = id;
  msg.state = state;
  assert_int_equal(pnut_telephony_call_publish(g_call, &msg), 0);
}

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

static void option(uint32_t screen, uint32_t row, uint32_t id)
{
  input(screen, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row, id);
}

static void choose_view(uint32_t screen, uint32_t view)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VIEW_CHOSEN;
  ev.kind.input.view = view;
  ev.kind.input.by_hand = !g_injected;
  push(&ev);
}

static void back(uint32_t screen)
{
  input(screen, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

/* Dial's line: echoed as typed, or submitted with the row focused */

static void dial_text(FAR const char *t, bool live, uint32_t row)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = PHONEAPP_DIAL;
  ev.kind.text.live = live;
  ev.kind.text.row = row;
  ev.kind.text.by_hand = !g_injected;
  strcpy(ev.kind.text.text, t);
  push(&ev);
}

/* Dial's line submitted by Enter held (choice 2B) */

static void dial_held(FAR const char *t, uint32_t row)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = PHONEAPP_DIAL;
  ev.kind.text.row = row;
  ev.kind.text.held = true;
  ev.kind.text.by_hand = !g_injected;
  strcpy(ev.kind.text.text, t);
  push(&ev);
}

static void text(uint32_t row, FAR const char *t)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = PHONEAPP_EDIT;
  ev.kind.text.row = row;
  ev.kind.text.by_hand = !g_injected;
  strcpy(ev.kind.text.text, t);
  push(&ev);
}

/* An Editor's text sent up: typed so far, or by Next */

static void edited(FAR const char *t, int why)
{
  pnut_ui_event_t ev;

  strcpy(g_sent_up, t);
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_EDITED_TAG;
  ev.kind.edited.screen = PHONEAPP_NODE;
  ev.kind.edited.serial = ++g_serial;
  ev.kind.edited.size = strlen(t);
  ev.kind.edited.why = why;
  ev.kind.edited.edited = true;
  ev.kind.edited.cursor = strlen(t);
  push(&ev);
}

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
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

static time_t fake_now(void)
{
  return NOW;
}

static void publish_time(void)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.zone, "Europe/Warsaw");
  strcpy(msg.rule, WARSAW);
  msg.seq = 1;
  assert_int_equal(pnut_time_change_publish(g_time, &msg), 0);
}

static void publish_change(uint32_t contacts, uint32_t calls)
{
  pnut_contacts_change_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.contacts = contacts;
  msg.calls = calls;
  assert_int_equal(pnut_contacts_change_publish(g_change, &msg), 0);
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, PHONEAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  if (!g_no_contacts)
    {
      assert_int_equal(pnut_contacts_serve(g_loop, PHONEAPP_CONTACTS, 0,
                                           &g_contacts_handlers, NULL,
                                           &g_contacts), 0);
    }

  assert_int_equal(pnut_telephony_serve(g_loop, PHONEAPP_TELEPHONY, 0,
                                        &g_tel_handlers, NULL, &g_tel), 0);
  assert_int_equal(pnut_contacts_change_advertise(g_loop, &g_change), 0);
  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time), 0);
  assert_int_equal(pnut_telephony_info_advertise(g_loop, &g_info), 0);
  assert_int_equal(pnut_telephony_call_advertise(g_loop, &g_call), 0);
  publish_time();
  publish_change(1, 1);

  phoneapp_init(g_app);
  g_app->now = fake_now;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_topic_unadvertise(g_change);
  pnut_topic_unadvertise(g_time);
  pnut_topic_unadvertise(g_info);
  pnut_topic_unadvertise(g_call);
  pnut_ui_close(&g_ui);
  if (!g_no_contacts)
    {
      pnut_contacts_close(&g_contacts);
    }

  pnut_telephony_close(&g_tel);
  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-phoneapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_streaming = false;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  strcpy(g_view, "contacts");
  memset(&g_token, 0, sizeof(g_token));
  g_action_call = 0;
  g_nshows = g_nupdates = g_nrows = g_resumes = g_leaves = 0;
  g_leave_puts = g_stop_shows = 0;
  g_written[0] = g_sent_up[0] = '\0';
  g_written_len = 0;
  g_serial = 0;
  memset(&g_show, 0, sizeof(g_show));
  g_nbook = 0;
  g_next_id = 0;
  g_lists = g_gets = g_puts = g_deletes = g_forgets = 0;
  g_put_fail = 0;
  g_deleted = 0;
  g_ncalls = 0;
  g_calls_number[0] = '\0';
  g_dials = 0;
  g_dial_fail = 0;
  g_dialed[0] = '\0';
  g_hang_ups = 0;
  g_hang_up_fail = 0;
  g_in_call = false;
  g_injected = false;
  g_no_contacts = false;
  g_matches = 0;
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

/* The last Show of a screen, or NULL */

static FAR const pnut_ui_show_request_t *shown(uint32_t screen)
{
  int i;

  for (i = (g_nshows < FAKE_SHOWS ? g_nshows : FAKE_SHOWS) - 1; i >= 0;
       i--)
    {
      if (g_shows[i].screen == screen)
        {
          return &g_shows[i];
        }
    }

  return NULL;
}

/* A Form's row of that id, or NULL */

static FAR const pnut_ui_form_row_t *
form_row(FAR const pnut_ui_show_request_t *s, uint32_t id)
{
  int i;

  for (i = 0; i < s->content.form.rows_count; i++)
    {
      if (s->content.form.rows[i].id == id)
        {
          return &s->content.form.rows[i];
        }
    }

  return NULL;
}

static bool has_option(FAR const pnut_ui_show_request_t *s, uint32_t id)
{
  int i;

  for (i = 0; i < s->options_count; i++)
    {
      if (s->options[i].id == id)
        {
          return true;
        }
    }

  return false;
}

/* Whether a screen has the header's views, that one shown */

static bool has_views(FAR const pnut_ui_show_request_t *s, uint32_t view)
{
  return s->has_views && s->views.view == view &&
         s->views.views_count >= 2;
}

static void add_node(FAR pnut_contacts_contact_t *c, FAR const char *mesh,
                     FAR const char *id)
{
  FAR pnut_contacts_node_t *node = &c->nodes[c->nodes_count++];

  strcpy(node->mesh, mesh);
  strcpy(node->id, id);
}

/* Three made-up contacts, the second with two numbers, an address, a
 * LoRa node and Show as
 */

static void three_contacts(void)
{
  FAR pnut_contacts_contact_t *c;

  add_contact("Ada", "Example", "+10005550100");
  c = add_contact("Ewa", "Example", "+10005550101");
  strcpy(c->show_as, "Mama");
  strcpy(c->numbers[1].number, "+10005550102");
  c->numbers[1].kind = PNUT_CONTACTS_NUMBER_KIND_HOME;
  c->numbers_count = 2;
  c->default_number = 1;
  strcpy(c->emails[0].address, "ewa@example.com");
  c->emails_count = 1;
  add_node(c, PNUT_NODE_MESHCORE, KEY_MAMA);
  add_contact("\xc5\x81ucja", "\xc5\xbb" "ak", "601 234 567");
}

static void four_calls(void)
{
  add_call("+10005550101", 2, "Mama", PNUT_CONTACTS_CALL_DIRECTION_IN,
           PNUT_CONTACTS_CALL_RESULT_MISSED, 0, NOW - 60);
  add_call("+48221234567", 0, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
           PNUT_CONTACTS_CALL_RESULT_ANSWERED, 70, NOW - 3600);
  add_call("+10005550100", 1, "Ada Example",
           PNUT_CONTACTS_CALL_DIRECTION_OUT,
           PNUT_CONTACTS_CALL_RESULT_ANSWERED, 250, NOW - 7200);
  add_call("", 0, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
           PNUT_CONTACTS_CALL_RESULT_MISSED, 0, NOW - 86400);
}

/****************************************************************************
 * Name: test_phoneapp_words
 *
 * Description:
 *   Initials by character, numbers grouped and dialled, a call's words, a
 *   time on a number's screen, a contact's name.
 ****************************************************************************/

static void test_phoneapp_words(void **state)
{
  pnut_contacts_contact_t c;
  pnut_contacts_call_t call;
  struct pnut_tz_s tz;
  char buf[64];

  phoneapp_initials("Ada Example", buf, sizeof(buf));
  assert_string_equal(buf, "AE");
  phoneapp_initials("Mama", buf, sizeof(buf));
  assert_string_equal(buf, "MA");
  phoneapp_initials("piotr w.", buf, sizeof(buf));
  assert_string_equal(buf, "PW");
  phoneapp_initials("\xc5\x81ucja \xc5\xbb" "ak", buf, sizeof(buf));
  assert_string_equal(buf, "\xc5\x81\xc5\xbb");
  phoneapp_initials("\xc5\x82\xc4\x85", buf, sizeof(buf));
  assert_string_equal(buf, "\xc5\x82\xc4\x85");
  assert_int_equal(phoneapp_initials("+10005550100", buf, sizeof(buf)), 0);
  assert_string_equal(buf, "");
  assert_int_equal(phoneapp_initials("", buf, sizeof(buf)), 0);
  phoneapp_initials("Ada Example", buf, 2);
  assert_string_equal(buf, "A");

  phoneapp_group("+48221234567", buf, sizeof(buf));
  assert_string_equal(buf, "+48 221 234 567");
  phoneapp_group("601234567", buf, sizeof(buf));
  assert_string_equal(buf, "601 234 567");
  phoneapp_group("0221234567", buf, sizeof(buf));
  assert_string_equal(buf, "0 221 234 567");
  phoneapp_group("601 234 567", buf, sizeof(buf));
  assert_string_equal(buf, "601 234 567");
  phoneapp_group("112", buf, sizeof(buf));
  assert_string_equal(buf, "112");
  phoneapp_group("*100#", buf, sizeof(buf));
  assert_string_equal(buf, "*100#");

  phoneapp_dialable("601 234 567", buf, sizeof(buf));
  assert_string_equal(buf, "601234567");
  phoneapp_dialable("+48 (22) 123-45", buf, sizeof(buf));
  assert_string_equal(buf, "+482212345");
  assert_int_equal(phoneapp_dialable("abc", buf, sizeof(buf)), 0);
  assert_string_equal(buf, "");
  assert_int_equal(phoneapp_dialable("1+2", buf, sizeof(buf)), 2);
  assert_string_equal(buf, "12");

  memset(&call, 0, sizeof(call));
  call.direction = PNUT_CONTACTS_CALL_DIRECTION_IN;
  call.result = PNUT_CONTACTS_CALL_RESULT_MISSED;
  phoneapp_describe(&call, buf, sizeof(buf));
  assert_string_equal(buf, "Missed");
  call.result = PNUT_CONTACTS_CALL_RESULT_ANSWERED;
  call.seconds = 250;
  phoneapp_describe(&call, buf, sizeof(buf));
  assert_string_equal(buf, "Incoming \xc2\xb7 4 min");
  call.seconds = 40;
  phoneapp_describe(&call, buf, sizeof(buf));
  assert_string_equal(buf, "Incoming \xc2\xb7 40 s");
  call.direction = PNUT_CONTACTS_CALL_DIRECTION_OUT;
  call.seconds = 720;
  phoneapp_describe(&call, buf, sizeof(buf));
  assert_string_equal(buf, "Outgoing \xc2\xb7 12 min");
  call.result = PNUT_CONTACTS_CALL_RESULT_UNANSWERED;
  phoneapp_describe(&call, buf, sizeof(buf));
  assert_string_equal(buf, "Outgoing \xc2\xb7 no answer");
  call.result = PNUT_CONTACTS_CALL_RESULT_DECLINED;
  phoneapp_describe(&call, buf, sizeof(buf));
  assert_string_equal(buf, "Declined");

  /* NOW is 14:07 in Warsaw (summer time), 12:07 UTC */

  assert_int_equal(pnut_tz_parse(WARSAW, &tz), 0);
  phoneapp_stamp(&tz, NOW, NOW - 3600, buf, sizeof(buf));
  assert_string_equal(buf, "13:07");
  phoneapp_stamp(&tz, NOW, NOW - 2 * 86400, buf, sizeof(buf));
  assert_string_equal(buf, "20.09 14:07");
  phoneapp_stamp(&tz, NOW, NOW - 300 * 86400, buf, sizeof(buf));
  assert_string_equal(buf, "26.11.2025");

  memset(&c, 0, sizeof(c));
  strcpy(c.numbers[0].number, "+10005550100");
  c.numbers_count = 1;
  phoneapp_name(&c, buf, sizeof(buf));
  assert_string_equal(buf, "+10005550100");
  strcpy(c.last, "Example");
  phoneapp_name(&c, buf, sizeof(buf));
  assert_string_equal(buf, "Example");
  strcpy(c.first, "Ada");
  phoneapp_name(&c, buf, sizeof(buf));
  assert_string_equal(buf, "Ada Example");
  strcpy(c.show_as, "Ada E.");
  phoneapp_name(&c, buf, sizeof(buf));
  assert_string_equal(buf, "Ada E.");

  /* A contact that is only a node: its id, short */

  memset(&c, 0, sizeof(c));
  add_node(&c, PNUT_NODE_MESHCORE, KEY_ROWAN);
  phoneapp_name(&c, buf, sizeof(buf));
  assert_string_equal(buf, ROWAN_SHORT);
  phoneapp_node_label(PNUT_NODE_MESHCORE, buf, sizeof(buf));
  assert_string_equal(buf, "MeshCore node");
  phoneapp_node_label(OTHER, buf, sizeof(buf));
  assert_string_equal(buf, "LoRa node");
}

/****************************************************************************
 * Name: test_phoneapp_contacts
 *
 * Description:
 *   The Contacts tile: the list, a row each (initials, name, default
 *   number), Options; its place kept; the Phone tile: Recent, empty.
 ****************************************************************************/

static void test_phoneapp_contacts(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  run(steps, 1);
  s = shown(PHONEAPP_LIST);
  assert_non_null(s);
  assert_string_equal(s->title, "Contacts");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(s->content.list.count, 3);
  assert_int_equal(s->content.list.rows_count, 3);
  assert_string_equal(s->content.list.rows[0].title, "Ada Example");
  assert_string_equal(s->content.list.rows[0].lead, "AE");
  assert_true(s->content.list.rows[0].initials);
  assert_string_equal(s->content.list.rows[0].detail, "+10005550100");
  assert_string_equal(s->content.list.rows[1].title, "Mama");
  assert_string_equal(s->content.list.rows[1].lead, "MA");
  assert_string_equal(s->content.list.rows[1].detail, "+10005550102");
  assert_string_equal(s->content.list.rows[2].lead, "\xc5\x81\xc5\xbb");
  assert_true(has_option(s, PHONEAPP_OPT_NEW));
  assert_true(has_views(s, PHONEAPP_VIEW_CONTACTS));
  assert_int_equal(g_resumes, 1);
  assert_int_equal(g_resume.token.bytes[1], PHONEAPP_VIEW_CONTACTS);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_LIST);
}

/****************************************************************************
 * Name: test_phoneapp_dial_tile
 *
 * Description:
 *   The Phone tile: Dial (PH1), a Readout: the line live, 32 characters,
 *   the letter keys' digits, * # +, drawn in threes; nothing typed, no
 *   rows; the hint; the call icon on the primary action; the header's
 *   views, Dial first and shown.  Recent with no calls: its middle Dial.
 ****************************************************************************/

static void recent_middle(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void test_phoneapp_dial_tile(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  static const struct step_s middle[] =
  {
    { 200, recent_middle },
    { 400, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_readout_t *r;

  strcpy(g_view, "dial");
  run(steps, 1);
  s = shown(PHONEAPP_DIAL);
  assert_non_null(s);
  r = &s->content.readout;
  assert_string_equal(s->title, "Dial");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_READOUT_TAG);
  assert_string_equal(s->middle_icon, "phone");
  assert_true(has_views(s, PHONEAPP_VIEW_DIAL));
  assert_int_equal(s->views.views_count, 3);
  assert_int_equal(s->views.views[0].id, PHONEAPP_VIEW_DIAL);
  assert_string_equal(s->views.views[0].label, "Dial");
  assert_string_equal(r->typed, "");
  assert_string_equal(r->accept, "0123456789*#+");
  assert_int_equal(r->max, 32);
  assert_true(r->live);
  assert_true(r->group);
  assert_false(r->has_result);
  assert_int_equal(r->rows_count, 0);
  assert_string_equal(r->hint, "Letter keys type their digit.");
  assert_null(shown(PHONEAPP_LIST));
  assert_null(shown(PHONEAPP_RECENT));

  strcpy(g_view, "recent");
  g_nshows = 0;
  run(middle, 2);
  s = shown(PHONEAPP_RECENT);
  assert_non_null(s);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(s->content.empty.heading, "No calls");
  assert_string_equal(s->content.empty.text, "Calls stay here for 90 days.");
  assert_false(s->middle_off);
  assert_string_equal(s->middle, "Dial");
  assert_true(has_views(s, PHONEAPP_VIEW_RECENT));
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
}

/****************************************************************************
 * Name: test_phoneapp_dial_match
 *
 * Description:
 *   Dial as typed: each echo asks Contacts which contacts hold the digits,
 *   one ask at a time; the Call row, the number in threes, "Number as
 *   typed"; the contacts after it, their initials, name, number grouped;
 *   the line never replaced.  Cleared: no rows.
 ****************************************************************************/

static FAR const pnut_ui_readout_t *dial_readout(void)
{
  int i;

  for (i = g_nupdates - 1; i >= 0; i--)
    {
      if (g_updates[i].which_change ==
          PNUT_UI_UPDATE_REQUEST_READOUT_TAG)
        {
          assert_int_equal(g_updates[i].screen, PHONEAPP_DIAL);
          return &g_updates[i].change.readout;
        }
    }

  fail();
  return NULL;
}

static int g_typed_updates;
static int g_rows_seen[3];

static void echo_digits(void)
{
  dial_text("1000555010", true, 0);
}

static void echo_more(void)
{
  g_rows_seen[0] = dial_readout()->rows_count;
  dial_text("10005550101", true, 0);
}

static void echo_cleared(void)
{
  g_rows_seen[1] = dial_readout()->rows_count;
  dial_text("", true, 0);
}

static void count_typed(void)
{
  int i;

  for (i = 0; i < g_nupdates; i++)
    {
      g_typed_updates += g_updates[i].which_change ==
                         PNUT_UI_UPDATE_REQUEST_TYPED_TAG;
    }
}

static void test_phoneapp_dial_match(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, echo_digits },
    { 300, echo_more },
    { 400, NULL },
  };

  static const struct step_s cleared[] =
  {
    { 200, echo_digits },
    { 300, echo_cleared },
    { 400, count_typed },
    { 500, NULL },
  };

  FAR const pnut_ui_readout_t *r;

  three_contacts();
  strcpy(g_view, "dial");
  run(steps, 3);
  assert_int_equal(g_rows_seen[0], 3);    /* Call, Ada, Mama */
  r = dial_readout();
  assert_int_equal(r->rows_count, 2);     /* Call, Mama's 0101 */
  assert_int_equal(r->rows[0].id, PHONEAPP_ROW_CALL);
  assert_string_equal(r->rows[0].lead, "phone");
  assert_false(r->rows[0].initials);
  assert_string_equal(r->rows[0].title, "Call 100 055 501 01");
  assert_string_equal(r->rows[0].detail, "Number as typed");
  assert_string_equal(r->rows[1].lead, "MA");
  assert_true(r->rows[1].initials);
  assert_string_equal(r->rows[1].title, "Mama");
  assert_string_equal(r->rows[1].detail, "+10 005 550 101");
  assert_int_equal(r->rows[1].id, 2 + PHONEAPP_ROW_CONTACT);
  assert_true(g_matches >= 2);

  g_nupdates = 0;
  g_typed_updates = 0;
  memset(g_rows_seen, 0, sizeof(g_rows_seen));
  run(cleared, 4);
  assert_int_equal(g_rows_seen[1], 3);
  assert_int_equal(dial_readout()->rows_count, 0);
  assert_int_equal(g_typed_updates, 0);   /* The line is the owner's */
}

/****************************************************************************
 * Name: test_phoneapp_dial_call
 *
 * Description:
 *   Enter calls the row focused: the Call row, the number as submitted
 *   (not the last echo); a contact's row, the number it showed; a row it
 *   never sent, nothing.  Without Contacts, Dial still shows and calls.
 ****************************************************************************/

static void call_typed(void)
{
  dial_text("555", true, 0);
  dial_text("5550199", false, PHONEAPP_ROW_CALL);
}

static void call_contact(void)
{
  dial_text("10005550100", true, 0);
}

static void call_contact_row(void)
{
  dial_text("10005550100", false, 1 + PHONEAPP_ROW_CONTACT);
}

static void call_unknown_row(void)
{
  dial_text("10005550100", false, 77);
}

static void test_phoneapp_dial_call(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, call_typed },
    { 300, call_contact },
    { 400, call_contact_row },
    { 500, call_unknown_row },
    { 700, NULL },
  };

  static const struct step_s alone[] =
  {
    { 200, call_typed },
    { 400, NULL },
  };

  three_contacts();
  strcpy(g_view, "dial");
  run(steps, 5);
  assert_int_equal(g_dials, 2);
  assert_string_equal(g_dialed, "+10005550100");

  g_no_contacts = true;
  g_dials = 0;
  g_nshows = 0;
  run(alone, 2);
  assert_non_null(shown(PHONEAPP_DIAL));
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "5550199");
}

/****************************************************************************
 * Name: test_phoneapp_dial_cant
 *
 * Description:
 *   When no call can be made, the Call row says why (Telephony's topic):
 *   SIM locked, Airplane mode, No SIM, No network, Phone off; Enter does
 *   nothing.  A code ending in # waits: "Codes come later".  An emergency
 *   number says the state and that the call may fail (Phone-Spec,
 *   emergency 07), with the modem on; Enter tapped calls no one, and held
 *   it is called whatever the state, at once.
 ****************************************************************************/

static char g_whys[8][49];
static int g_why;

static void why_seen(void)
{
  strlcpy(g_whys[g_why++], dial_readout()->rows[0].detail,
          sizeof(g_whys[0]));
}

static void cant_type(void)
{
  dial_text("5550199", true, 0);
}

static void cant_locked(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN,
               PNUT_TELEPHONY_INFO_REGISTRATION_NOT_REGISTERED, 0);
}

/* Airplane mode as Telephony tells it: the modem on, off the air
 * (AT+CFUN=4), its SIM still read, no network
 */

static void publish_airplane(void)
{
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_READY,
               PNUT_TELEPHONY_INFO_REGISTRATION_NOT_REGISTERED,
               PNUT_TELEPHONY_INFO_REASON_AIRPLANE);
}

static void cant_airplane(void)
{
  why_seen();
  dial_text("5550199", false, PHONEAPP_ROW_CALL);
  publish_airplane();
}

static void cant_no_sim(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_ABSENT, 0, 0);
}

static void cant_no_network(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_READY,
               PNUT_TELEPHONY_INFO_REGISTRATION_SEARCHING, 0);
}

static void cant_off(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_OFF, 0, 0,
               PNUT_TELEPHONY_INFO_REASON_DISABLED);
}

static void cant_code(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_READY,
               PNUT_TELEPHONY_INFO_REGISTRATION_HOME, 0);
  dial_text("*100#", true, 0);
}

static void cant_code_enter(void)
{
  why_seen();
  dial_text("*100#", false, PHONEAPP_ROW_CALL);
  publish_airplane();
  dial_text("112", true, 0);
}

static void cant_emergency(void)
{
  why_seen();
  g_rows_seen[1] = g_nupdates;
  dial_text("112", false, PHONEAPP_ROW_CALL);
}

static void cant_emergency_held(void)
{
  g_rows_seen[0] = g_dials;
  g_rows_seen[1] = g_nupdates - g_rows_seen[1];
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void test_phoneapp_dial_cant(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, cant_type },
    { 300, cant_locked },
    { 400, cant_airplane },
    { 500, cant_no_sim },
    { 600, cant_no_network },
    { 700, cant_off },
    { 800, cant_code },
    { 900, cant_code_enter },
    { 1000, cant_emergency },
    { 1100, cant_emergency_held },
    { 1300, NULL },
  };

  int i;

  g_why = 0;
  strcpy(g_view, "dial");
  run(steps, 11);
  assert_string_equal(g_whys[0], "Number as typed");
  assert_string_equal(g_whys[1], "SIM locked");
  assert_string_equal(g_whys[2], "Airplane mode");
  assert_string_equal(g_whys[3], "No SIM");
  assert_string_equal(g_whys[4], "No network");
  assert_string_equal(g_whys[5], "Phone off");
  assert_string_equal(g_whys[6], "Codes come later");
  assert_string_equal(g_whys[7], "Airplane mode, the call may fail");
  assert_string_equal(dial_readout()->rows[0].detail,
                      "Airplane mode, the call may fail");
  assert_int_equal(dial_readout()->hold_count, 1);
  assert_int_equal(dial_readout()->hold[0], PHONEAPP_ROW_CALL);
  assert_int_equal(g_rows_seen[0], 0);    /* Enter tapped: no call, */
  assert_int_equal(g_rows_seen[1], 1);    /* ... the line marked again */
  assert_int_equal(g_dials, 1);           /* Held, in airplane mode */
  assert_string_equal(g_dialed, "112");
  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      assert_false(g_shows[i].sheet);     /* Never asked */
    }
}

/****************************************************************************
 * Name: test_phoneapp_dial_emergency_off
 *
 * Description:
 *   112 with the modem not on: Telephony places no call then (NO_MODEM),
 *   whatever the number, so its row says it can't call, never that the
 *   call may fail.  No SIM as Telephony tells it: the SIM read absent, the
 *   modem still on (a try reaches the modem), then the modem going off
 *   for it, a change of the modem's alone.  Back on, a try again.  Enter
 *   held still calls (tapped, no one, as ever): Telephony, not the app,
 *   refuses.
 ****************************************************************************/

static void off_no_sim(void)
{
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_ABSENT,
               PNUT_TELEPHONY_INFO_REGISTRATION_NOT_REGISTERED, 0);
}

static void off_type(void)
{
  dial_text("112", true, 0);
}

static void off_stopping(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_STOPPING, 0, 0,
               PNUT_TELEPHONY_INFO_REASON_NO_SIM);
}

static void off_off(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_OFF, 0, 0,
               PNUT_TELEPHONY_INFO_REASON_NO_SIM);
}

static void off_disabled(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_OFF, 0, 0,
               PNUT_TELEPHONY_INFO_REASON_DISABLED);
}

static void off_back(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON,
               PNUT_TELEPHONY_INFO_SIM_READY,
               PNUT_TELEPHONY_INFO_REGISTRATION_SEARCHING, 0);
}

static void off_again(void)
{
  why_seen();
  publish_info(PNUT_TELEPHONY_INFO_MODEM_OFF, 0, 0,
               PNUT_TELEPHONY_INFO_REASON_NO_SIM);
}

static void off_enter(void)
{
  why_seen();
  dial_text("112", false, PHONEAPP_ROW_CALL);
}

static void off_held(void)
{
  g_rows_seen[0] = g_dials;
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void test_phoneapp_dial_emergency_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, off_no_sim },
    { 250, off_type },
    { 400, off_stopping },
    { 500, off_off },
    { 600, off_disabled },
    { 700, off_back },
    { 800, off_again },
    { 900, off_enter },
    { 1000, off_held },
    { 1200, NULL },
  };

  int i;

  g_why = 0;
  strcpy(g_view, "dial");
  run(steps, 10);
  assert_string_equal(g_whys[0], "No SIM, the call may fail");
  assert_string_equal(g_whys[1], "No SIM \xc2\xb7 can\xe2\x80\x99t call");
  assert_string_equal(g_whys[2], "No SIM \xc2\xb7 can\xe2\x80\x99t call");
  assert_string_equal(g_whys[3], "Phone off \xc2\xb7 can\xe2\x80\x99t call");
  assert_string_equal(g_whys[4], "No network, the call may fail");
  assert_string_equal(g_whys[5], "No SIM \xc2\xb7 can\xe2\x80\x99t call");
  assert_int_equal(g_rows_seen[0], 0);    /* Enter tapped: no call */
  assert_int_equal(g_dials, 1);           /* Held: Telephony decides */
  assert_string_equal(g_dialed, "112");
  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      assert_false(g_shows[i].sheet);     /* Never asked */
    }
}

/****************************************************************************
 * Name: test_phoneapp_emergency
 *
 * Description:
 *   112 and 911 typed in Dial (choice 2B, phone.md: one key must not reach
 *   them): the Readout asks for Enter held, its hint says so.  Enter
 *   tapped on 911 before any echo told it calls no one, and the line is
 *   marked; Enter held on 112 calls it at once, no Confirm.  Typed on to
 *   an ordinary number the ask is off, back to 112 on again; Enter held
 *   on an ordinary number calls it, as Enter tapped does.
 ****************************************************************************/

static bool g_marked[3];
static char g_hints[3][100];

static void marked(int i)
{
  FAR const pnut_ui_readout_t *r = dial_readout();

  g_marked[i] = r->hold_count == 1 && r->hold[0] == PHONEAPP_ROW_CALL;
  strlcpy(g_hints[i], r->hint, sizeof(g_hints[i]));
}

static void emergency_tapped(void)
{
  dial_text("911", false, PHONEAPP_ROW_CALL);   /* No echo of it first */
}

static void emergency_held(void)
{
  marked(0);
  g_rows_seen[0] = g_dials;
  g_rows_seen[1] = g_nupdates;
  strlcpy(g_whys[0], dial_readout()->rows[0].title, sizeof(g_whys[0]));
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void emergency_typed_on(void)
{
  g_rows_seen[2] = g_dials;
  dial_text("1123", true, 0);
}

static void emergency_echo(void)
{
  marked(1);
  dial_text("112", true, 0);
}

static void emergency_ordinary(void)
{
  marked(2);
  dial_held("5550199", PHONEAPP_ROW_CALL);
}

static void test_phoneapp_emergency(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, emergency_tapped },
    { 300, emergency_held },
    { 400, emergency_typed_on },
    { 500, emergency_echo },
    { 600, emergency_ordinary },
    { 800, NULL },
  };

  int i;

  strcpy(g_view, "dial");
  run(steps, 6);
  assert_int_equal(g_rows_seen[0], 0);    /* 911 tapped: no call */
  assert_int_equal(g_rows_seen[1], 2);    /* Marked at once, then its
                                           * contacts' rows */
  assert_true(g_marked[0]);
  assert_string_equal(g_hints[0], "Hold Enter to call.");
  assert_string_equal(g_whys[0], "Call 911");
  assert_int_equal(g_rows_seen[2], 1);    /* 112 held: called at once */
  assert_false(g_marked[1]);              /* 1123: not marked */
  assert_string_equal(g_hints[1], "Letter keys type their digit.");
  assert_true(g_marked[2]);               /* Echoed 112: marked */
  assert_string_equal(g_hints[2], "Hold Enter to call.");
  assert_int_equal(g_dials, 2);           /* Held, an ordinary one */
  assert_string_equal(g_dialed, "5550199");
  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      assert_false(g_shows[i].sheet);     /* Never asked */
    }
}

/****************************************************************************
 * Name: test_phoneapp_emergency_contact
 *
 * Description:
 *   A contact whose number is 112 matches what is typed: Dial asks for
 *   Enter held on its row alone; Enter tapped on that row calls no one,
 *   held it calls 112; Enter tapped on the Call row calls what is typed,
 *   as ever.
 ****************************************************************************/

static uint32_t g_marks[2][4];            /* The rows marked, as seen */
static int g_nmarks[2];

static void marks(int i)
{
  FAR const pnut_ui_readout_t *r = dial_readout();

  g_nmarks[i] = r->hold_count;
  memcpy(g_marks[i], r->hold, r->hold_count * sizeof(r->hold[0]));
  strlcpy(g_hints[i], r->hint, sizeof(g_hints[i]));
}

static void contact_typed(void)
{
  dial_text("11", true, 0);
}

static void contact_tapped(void)
{
  marks(0);
  g_rows_seen[0] = dial_readout()->rows_count;
  dial_text("11", false, 1 + PHONEAPP_ROW_CONTACT);
}

static void contact_held(void)
{
  g_rows_seen[1] = g_dials;
  dial_held("11", 1 + PHONEAPP_ROW_CONTACT);
}

static void contact_call_row(void)
{
  g_rows_seen[2] = g_dials;
  dial_text("11", false, PHONEAPP_ROW_CALL);
}

static void test_phoneapp_emergency_contact(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, contact_typed },
    { 300, contact_tapped },
    { 400, contact_held },
    { 600, contact_call_row },
    { 800, NULL },
  };

  add_contact("Help", "Line", "112");
  strcpy(g_view, "dial");
  run(steps, 5);
  assert_int_equal(g_rows_seen[0], 2);    /* Call 11, Help Line */
  assert_int_equal(g_nmarks[0], 1);       /* Help Line's row alone */
  assert_int_equal(g_marks[0][0], 1 + PHONEAPP_ROW_CONTACT);
  assert_string_equal(g_hints[0], "Hold Enter to call.");
  assert_int_equal(g_rows_seen[1], 0);    /* Tapped on it: no call */
  assert_int_equal(g_rows_seen[2], 1);    /* Held: 112 */
  assert_int_equal(g_dials, 2);           /* Call 11, tapped: 11 */
  assert_string_equal(g_dialed, "11");
}

/****************************************************************************
 * Name: test_phoneapp_emergency_typed_contact
 *
 * Description:
 *   112 typed, and a contact whose ordinary number holds it (601 112
 *   345): Dial asks for Enter held on the Call row alone; Enter tapped on
 *   the contact's row calls that contact, never 112.
 ****************************************************************************/

static void typed_contact_typed(void)
{
  dial_text("112", true, 0);
}

static void typed_contact_tapped(void)
{
  marks(0);
  g_rows_seen[0] = dial_readout()->rows_count;
  dial_text("112", false, PHONEAPP_ROW_CALL);       /* No call */
}

static void typed_contact_row(void)
{
  g_rows_seen[1] = g_dials;
  dial_text("112", false, 1 + PHONEAPP_ROW_CONTACT);
}

static void test_phoneapp_emergency_typed_contact(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, typed_contact_typed },
    { 300, typed_contact_tapped },
    { 400, typed_contact_row },
    { 600, NULL },
  };

  int i;

  add_contact("Ola", "Example", "601 112 345");
  strcpy(g_view, "dial");
  run(steps, 4);
  assert_int_equal(g_rows_seen[0], 2);    /* Call 112, Ola Example */
  assert_int_equal(g_nmarks[0], 1);       /* The Call row alone */
  assert_int_equal(g_marks[0][0], PHONEAPP_ROW_CALL);
  assert_string_equal(g_hints[0], "Hold Enter to call.");
  assert_int_equal(g_rows_seen[1], 0);    /* 112 tapped: no call */
  assert_int_equal(g_dials, 1);           /* Ola's, tapped */
  assert_string_equal(g_dialed, "601112345");
  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      assert_false(g_shows[i].sheet);     /* Never asked */
    }
}

/****************************************************************************
 * Name: test_phoneapp_emergency_row
 *
 * Description:
 *   112 called back from Recent, which has no line to hold: asked first,
 *   a Confirm; Cancel calls no one; confirmed, dialled.
 ****************************************************************************/

static void row_ask(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_MIDDLE, 105, 0);
}

static void row_cancel(void)
{
  g_rows_seen[0] = g_dials;
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
  row_ask();
}

static void row_confirm(void)
{
  g_rows_seen[1] = g_dials;
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void four_calls_112(void)
{
  four_calls();
  add_call("112", 0, "", PNUT_CONTACTS_CALL_DIRECTION_OUT,
           PNUT_CONTACTS_CALL_RESULT_ANSWERED, 40, NOW - 30);
}

static void test_phoneapp_emergency_row(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, row_ask },
    { 400, row_cancel },
    { 500, row_confirm },
    { 700, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  four_calls_112();
  strcpy(g_view, "recent");
  run(steps, 4);
  assert_int_equal(g_rows_seen[0], 0);
  assert_int_equal(g_rows_seen[1], 0);
  s = shown(PHONEAPP_SHEET);
  assert_non_null(s);
  assert_true(s->sheet);
  assert_string_equal(s->content.confirm.question, "Call 112?");
  assert_string_equal(s->content.confirm.detail,
                      "This calls the emergency services.");
  assert_string_equal(s->content.confirm.confirm, "Call");
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "112");
}

/****************************************************************************
 * Name: test_phoneapp_emergency_left
 *
 * Description:
 *   112 asked from Recent, its Confirm left for a missed call's
 *   notification (Recent): another number is called from there.
 ****************************************************************************/

static void left_notified(void)
{
  pnut_ui_event_t ev;
  uint32_t call = 101;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, "recent");
  memcpy(ev.kind.notified.action_data.bytes, &call, 4);
  ev.kind.notified.action_data.size = 4;
  push(&ev);
}

static void left_call_back(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_MIDDLE, 101, 0);
}

static void test_phoneapp_emergency_left(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, row_ask },
    { 400, left_notified },
    { 600, left_call_back },
    { 800, NULL },
  };

  three_contacts();
  four_calls_112();
  strcpy(g_view, "recent");
  run(steps, 4);
  assert_true(shown(PHONEAPP_SHEET) != NULL);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "+10005550101");
}

/****************************************************************************
 * Name: test_phoneapp_emergency_in_call
 *
 * Description:
 *   112 held while a call is under way: Telephony answers IN_CALL;
 *   that call is hung up, and 112 is dialled only once its end (ENDED on
 *   the call topic) comes; an end the topic told before, or another
 *   call's, does not count.  An ordinary number refused IN_CALL hangs
 *   nothing up.  The hang-up finding no call any more: dialled at once.
 ****************************************************************************/

static void in_call_ordinary(void)
{
  g_in_call = true;
  publish_call(4, PNUT_TELEPHONY_CALL_STATE_ENDED);
  publish_call(5, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  dial_text("5550199", false, PHONEAPP_ROW_CALL);
}

static void in_call_112(void)
{
  g_rows_seen[0] = g_hang_ups;
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void in_call_other_end(void)
{
  g_rows_seen[1] = g_dials;               /* 5550199, 112 refused */
  publish_call(4, PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void in_call_ended(void)
{
  g_rows_seen[2] = g_dials;
  publish_call(5, PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void no_call_any_more(void)
{
  g_in_call = true;
  g_hang_up_fail = PNUT_TELEPHONY_ERROR_CODE_NO_CALL;
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void test_phoneapp_emergency_in_call(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, in_call_ordinary },
    { 300, in_call_112 },
    { 600, in_call_other_end },
    { 700, in_call_ended },
    { 900, NULL },
  };

  static const struct step_s gone[] =
  {
    { 200, no_call_any_more },
    { 600, NULL },
  };

  strcpy(g_view, "dial");
  run(steps, 5);
  assert_int_equal(g_rows_seen[0], 0);    /* Not for an ordinary one */
  assert_int_equal(g_rows_seen[1], 2);
  assert_int_equal(g_rows_seen[2], 2);    /* Another call's end: no */
  assert_int_equal(g_hang_ups, 1);
  assert_int_equal(g_dials, 3);
  assert_string_equal(g_dialed, "112");

  g_dials = 0;
  g_hang_ups = 0;
  g_nshows = 0;
  run(gone, 2);
  assert_int_equal(g_hang_ups, 1);
  assert_int_equal(g_dials, 2);
  assert_string_equal(g_dialed, "112");
}

/****************************************************************************
 * Name: test_phoneapp_emergency_late
 *
 * Description:
 *   112 held while a call is under way, and no end told for that call
 *   in time: 112 dialled anyway, the last time.
 ****************************************************************************/

static void late_112(void)
{
  g_in_call = true;
  g_app->hang_up_ms = 300;
  publish_call(5, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void late_waiting(void)
{
  g_rows_seen[0] = g_dials;
}

static void test_phoneapp_emergency_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, late_112 },
    { 350, late_waiting },
    { 800, NULL },
  };

  strcpy(g_view, "dial");
  run(steps, 3);
  assert_int_equal(g_rows_seen[0], 1);    /* Refused, waiting */
  assert_int_equal(g_hang_ups, 1);
  assert_int_equal(g_dials, 2);
  assert_string_equal(g_dialed, "112");
}

/****************************************************************************
 * Name: test_phoneapp_emergency_refused
 *
 * Description:
 *   112 called by Enter held (Enter tapped first: no call) with no SIM,
 *   the modem off (as Telephony leaves it), and Telephony refuses it
 *   (NO_MODEM): Dial says so, "Couldn't call" and why, the number left in
 *   the line; once the line changes, it says what it says of any 112.
 *   Refused for another reason (its commands queue full), with no state
 *   to tell: "Try again".
 ****************************************************************************/

static void refused_type(void)
{
  publish_info(PNUT_TELEPHONY_INFO_MODEM_OFF, 0, 0,
               PNUT_TELEPHONY_INFO_REASON_NO_SIM);
  dial_text("112", true, 0);
}

static void refused_enter(void)
{
  why_seen();
  dial_text("112", false, PHONEAPP_ROW_CALL);
}

static void refused_held(void)
{
  g_dial_fail = PNUT_TELEPHONY_ERROR_CODE_NO_MODEM;
  g_rows_seen[0] = g_nshows;
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void refused_seen(void)
{
  g_rows_seen[1] = g_nshows;
  strlcpy(g_whys[g_why++], g_show.content.readout.rows[0].detail,
          sizeof(g_whys[0]));
  dial_text("11", true, 0);
}

static void refused_again(void)
{
  why_seen();
  dial_text("112", true, 0);
}

static void refused_busy(void)
{
  publish_info(PNUT_TELEPHONY_INFO_MODEM_ON, PNUT_TELEPHONY_INFO_SIM_READY,
               PNUT_TELEPHONY_INFO_REGISTRATION_HOME, 0);
}

static void refused_busy_held(void)
{
  g_dial_fail = PNUT_TELEPHONY_ERROR_CODE_BUSY;
  dial_held("911", PHONEAPP_ROW_CALL);
}

static void test_phoneapp_emergency_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, refused_type },
    { 300, refused_enter },
    { 400, refused_held },
    { 600, refused_seen },
    { 700, refused_again },
    { 800, why_seen },
    { 900, NULL },
  };

  static const struct step_s busy[] =
  {
    { 200, refused_busy },
    { 300, refused_busy_held },
    { 500, NULL },
  };

  g_why = 0;
  strcpy(g_view, "dial");
  run(steps, 7);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "112");
  assert_string_equal(g_whys[0], "No SIM \xc2\xb7 can\xe2\x80\x99t call");

  /* Dial again, as it was, saying the call was not placed */

  assert_int_equal(g_rows_seen[1], g_rows_seen[0] + 1);
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
  assert_string_equal(g_show.content.readout.typed, "112");
  assert_string_equal(g_whys[1],
                      "Couldn\xe2\x80\x99t call \xc2\xb7 No SIM");
  assert_string_equal(g_whys[2], "No SIM");
  assert_string_equal(g_whys[3], "No SIM \xc2\xb7 can\xe2\x80\x99t call");
  assert_int_equal(g_app->emergency, PHONEAPP_EMERGENCY_NONE);

  g_dials = 0;
  g_nshows = 0;
  run(busy, 3);
  assert_int_equal(g_dials, 1);
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
  assert_string_equal(g_show.content.readout.typed, "911");
  assert_string_equal(g_show.content.readout.rows[0].detail,
                      "Couldn\xe2\x80\x99t call \xc2\xb7 Try again");
}

/****************************************************************************
 * Name: test_phoneapp_emergency_hang_up_refused
 *
 * Description:
 *   112 called by Enter held while a call is under way, and that call's
 *   hang-up refused (Telephony busy): the wait goes on, and at its end 112
 *   is dialled anyway, the last time.  Refused again, the call still
 *   there, Dial says so; behind meanwhile, once on top again.
 ****************************************************************************/

static void hung_112(void)
{
  g_in_call = true;
  g_hang_up_fail = PNUT_TELEPHONY_ERROR_CODE_BUSY;
  publish_call(5, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
}

static void hung_held(void)
{
  g_app->hang_up_ms = 300;
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void hung_hidden(void)
{
  g_rows_seen[0] = g_dials;
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  g_rows_seen[1] = g_nshows;
}

static void hung_shown(void)
{
  g_rows_seen[2] = g_nshows;
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_phoneapp_emergency_hang_up_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, hung_112 },
    { 300, hung_held },
    { 450, hung_hidden },
    { 900, hung_shown },
    { 1100, NULL },
  };

  strcpy(g_view, "dial");
  run(steps, 5);
  assert_int_equal(g_rows_seen[0], 1);    /* Refused, waiting */
  assert_int_equal(g_hang_ups, 1);
  assert_int_equal(g_dials, 2);           /* The last try */
  assert_string_equal(g_dialed, "112");
  assert_int_equal(g_rows_seen[2], g_rows_seen[1]);   /* Not behind */
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
  assert_string_equal(g_show.content.readout.typed, "112");
  assert_string_equal(g_show.content.readout.rows[0].detail,
                      "Couldn\xe2\x80\x99t call \xc2\xb7 In a call");
  assert_int_equal(g_app->emergency, PHONEAPP_EMERGENCY_NONE);
}

/****************************************************************************
 * Name: test_phoneapp_emergency_refused_recent
 *
 * Description:
 *   112 called back from Recent and refused: Dial comes up with 112 in
 *   the line and says the call was not placed.
 ****************************************************************************/

static void recent_112(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_MIDDLE, 105, 0);
}

static void recent_refused(void)
{
  g_dial_fail = PNUT_TELEPHONY_ERROR_CODE_BUSY;
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void test_phoneapp_emergency_refused_recent(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, recent_112 },
    { 300, recent_refused },
    { 500, NULL },
  };

  four_calls();
  add_call("112", 0, "", PNUT_CONTACTS_CALL_DIRECTION_OUT,
           PNUT_CONTACTS_CALL_RESULT_ANSWERED, 30, NOW - 90000);
  strcpy(g_view, "recent");
  run(steps, 3);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "112");
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
  assert_true(has_views(&g_show, PHONEAPP_VIEW_DIAL));
  assert_string_equal(g_show.content.readout.typed, "112");
  assert_string_equal(g_show.content.readout.rows[0].detail,
                      "Couldn\xe2\x80\x99t call \xc2\xb7 Try again");
}

/****************************************************************************
 * Name: test_phoneapp_dial_place
 *
 * Description:
 *   Behind on Dial, its place: the number as last echoed; started again
 *   with it, Dial with that number, its matches asked.  Shown again: the
 *   line as echoed.  Recent's view menu: Dial chosen.
 ****************************************************************************/

static void place_type(void)
{
  dial_text("6012345", true, 0);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void to_dial(void)
{
  choose_view(PHONEAPP_RECENT, PHONEAPP_VIEW_DIAL);
}

static void test_phoneapp_dial_place(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, place_type },
    { 400, NULL },
  };

  static const struct step_s again[] =
  {
    { 300, NULL },
  };

  static const struct step_s chosen[] =
  {
    { 200, to_dial },
    { 400, NULL },
  };

  three_contacts();
  strcpy(g_view, "dial");
  run(steps, 2);
  assert_string_equal(g_show.content.readout.typed, "6012345");
  assert_int_equal(g_resume.token.bytes[1], PHONEAPP_VIEW_DIAL);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_DIAL);

  g_token.size = g_resume.token.size;
  memcpy(g_token.bytes, g_resume.token.bytes, g_token.size);
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_view[0] = '\0';
  g_nshows = 0;
  g_nupdates = 0;
  run(again, 1);
  assert_int_equal(g_shows[0].screen, PHONEAPP_DIAL);
  assert_string_equal(g_shows[0].content.readout.typed, "6012345");
  assert_int_equal(dial_readout()->rows_count, 2);  /* Łucja's 601... */

  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  strcpy(g_view, "recent");
  g_nshows = 0;
  run(chosen, 2);
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
  assert_true(has_views(&g_show, PHONEAPP_VIEW_DIAL));
}

/****************************************************************************
 * Name: test_phoneapp_empty
 *
 * Description:
 *   No contacts: Empty, its middle New, which opens New contact.
 ****************************************************************************/

static void press_new(void)
{
  input(PHONEAPP_LIST, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void test_phoneapp_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, press_new },
    { 400, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  run(steps, 2);
  s = shown(PHONEAPP_LIST);
  assert_non_null(s);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(s->content.empty.heading, "No contacts");
  assert_string_equal(s->middle, "New");
  assert_false(s->middle_off);
  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  assert_string_equal(s->title, "New contact");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_FORM_TAG);
}

/****************************************************************************
 * Name: test_phoneapp_contact
 *
 * Description:
 *   A contact opened: its numbers, the default first, each to call (its
 *   icon), its address, node and names; the middle Call; E on a number
 *   asks Telephony (the fake) to call it, digits only; Back: the list.
 ****************************************************************************/

static void open_mama(void)
{
  input(PHONEAPP_LIST, PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void call_home(void)
{
  input(PHONEAPP_CONTACT, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        PHONEAPP_ITEM_NUMBER + 0, 0);
}

static void contact_back(void)
{
  back(PHONEAPP_CONTACT);
}

static void test_phoneapp_contact(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, call_home },
    { 400, contact_back },
    { 600, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_detail_t *d;

  three_contacts();
  run(steps, 4);
  s = shown(PHONEAPP_CONTACT);
  assert_non_null(s);
  assert_string_equal(s->title, "Mama");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_DETAIL_TAG);
  d = &s->content.detail;
  assert_int_equal(d->items_count, 6);
  assert_int_equal(d->items[0].id, PHONEAPP_ITEM_NUMBER + 1);
  assert_string_equal(d->items[0].label, "Home");
  assert_string_equal(d->items[0].value.text, "+10005550102");
  assert_string_equal(d->items[0].icon, "phone");
  assert_int_equal(d->items[1].id, PHONEAPP_ITEM_NUMBER + 0);
  assert_string_equal(d->items[1].label, "Mobile");
  assert_string_equal(d->items[2].label, "Email");
  assert_int_equal(d->items[2].id, 0);
  assert_string_equal(d->items[3].label, "MeshCore node");
  assert_string_equal(d->items[3].value.text,
                      "7F3A 0123 \xe2\x80\xa6 89AB");
  assert_int_equal(d->items[3].id, 0);
  assert_string_equal(d->items[4].label, "Full name");
  assert_string_equal(d->items[4].value.text, "Ewa Example");
  assert_string_equal(d->items[5].label, "Show as");
  assert_string_equal(s->middle, "Call");
  assert_true(has_option(s, PHONEAPP_OPT_CALL));
  assert_true(has_option(s, PHONEAPP_OPT_EDIT));
  assert_true(has_option(s, PHONEAPP_OPT_FAVOURITE));
  assert_true(has_option(s, PHONEAPP_OPT_DELETE));
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "+10005550101");
  assert_int_equal(g_show.screen, PHONEAPP_LIST);   /* Back */
  assert_int_equal(g_show.focus, 2);
  assert_int_equal(g_leaves, 0);
}

/****************************************************************************
 * Name: test_phoneapp_no_number
 *
 * Description:
 *   A contact with an address only: nothing to call, the middle off.
 ****************************************************************************/

static void open_first(void)
{
  input(PHONEAPP_LIST, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void test_phoneapp_no_number(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_first },
    { 400, NULL },
  };

  FAR pnut_contacts_contact_t *c;
  FAR const pnut_ui_show_request_t *s;

  c = add_contact("Base", "camp", NULL);
  strcpy(c->emails[0].address, "camp@example.com");
  c->emails_count = 1;
  run(steps, 2);
  s = shown(PHONEAPP_CONTACT);
  assert_non_null(s);
  assert_true(s->middle_off);
  assert_false(has_option(s, PHONEAPP_OPT_CALL));
  assert_int_equal(s->content.detail.items[0].id, 0);
}

/****************************************************************************
 * Name: test_phoneapp_delete
 *
 * Description:
 *   Delete contact asks first, naming the contact; Cancel deletes
 *   nothing; Delete deletes it and shows the list again.
 ****************************************************************************/

static void ask_delete(void)
{
  option(PHONEAPP_CONTACT, PHONEAPP_ITEM_NUMBER, PHONEAPP_OPT_DELETE);
}

static void cancel(void)
{
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static void confirm(void)
{
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void test_phoneapp_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, ask_delete },
    { 350, cancel },
    { 400, ask_delete },
    { 450, confirm },
    { 700, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  run(steps, 6);
  s = shown(PHONEAPP_SHEET);
  assert_non_null(s);
  assert_true(s->sheet);
  assert_string_equal(s->content.confirm.question, "Delete Mama?");
  assert_string_equal(s->content.confirm.detail,
                      "Numbers and addresses go from this phone. Calls "
                      "stay in Recent.");
  assert_string_equal(s->content.confirm.confirm, "Delete");
  assert_int_equal(g_deletes, 1);
  assert_int_equal(g_deleted, 2);
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
  assert_int_equal(g_show.content.list.count, 2);
}

/****************************************************************************
 * Name: test_phoneapp_favourite
 *
 * Description:
 *   Options › Add to favourites: the contact put whole, a favourite; its
 *   screen offers Remove from favourites then.
 ****************************************************************************/

static void favour(void)
{
  option(PHONEAPP_CONTACT, PHONEAPP_ITEM_NUMBER, PHONEAPP_OPT_FAVOURITE);
}

static void test_phoneapp_favourite(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, favour },
    { 500, NULL },
  };

  int i;

  three_contacts();
  run(steps, 3);
  assert_int_equal(g_puts, 1);
  assert_true(g_put.favourite);
  assert_int_equal(g_put.numbers_count, 2);
  assert_int_equal(g_put.nodes_count, 1);
  assert_int_equal(g_put.default_number, 1);
  assert_int_equal(g_show.screen, PHONEAPP_CONTACT);
  for (i = 0; i < g_show.options_count; i++)
    {
      if (g_show.options[i].id == PHONEAPP_OPT_FAVOURITE)
        {
          assert_string_equal(g_show.options[i].label,
                              "Remove from favourites");
        }
    }
}

/****************************************************************************
 * Name: test_phoneapp_edit_whole
 *
 * Description:
 *   Edit shows four numbers, two addresses and the nodes; what it does
 *   not show (two numbers more, an address's end past 64 bytes) is put
 *   back whole when the first name changes, and so is a node on a mesh it
 *   does not know; an address committed as shown (cut) stays whole.
 ****************************************************************************/

static void edit_it(void)
{
  option(PHONEAPP_CONTACT, PHONEAPP_ITEM_NUMBER, PHONEAPP_OPT_EDIT);
}

static void type_first(void)
{
  text(PHONEAPP_ROW_FIRST, "Adela");
}

static void type_email_as_shown(void)
{
  char shown_text[65];

  memset(shown_text, 'a', 64);
  shown_text[64] = '\0';
  text(PHONEAPP_ROW_EMAIL, shown_text);
}

static void edit_back(void)
{
  back(PHONEAPP_EDIT);
}

static void test_phoneapp_edit_whole(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_first },
    { 300, edit_it },
    { 400, type_first },
    { 450, type_email_as_shown },
    { 500, edit_back },
    { 800, NULL },
  };

  FAR pnut_contacts_contact_t *c;
  FAR const pnut_ui_show_request_t *s;
  int i;

  c = add_contact("Ada", "Example", "+10005550100");
  for (i = 1; i < 6; i++)
    {
      snprintf(c->numbers[i].number, sizeof(c->numbers[i].number),
               "+1000555010%d", i);
      c->numbers[i].kind = PNUT_CONTACTS_NUMBER_KIND_WORK;
    }

  c->numbers_count = 6;
  c->default_number = 5;
  memset(c->emails[0].address, 'a', 100);
  c->emails_count = 1;
  add_node(c, OTHER, "node-0a1b");
  run(steps, 6);

  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  assert_string_equal(s->title, "Edit contact");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_FORM_TAG);
  assert_int_equal(s->content.form.rows_count, 12);
  assert_string_equal(form_row(s, PHONEAPP_ROW_FIRST)->value.text, "Ada");
  assert_string_equal(form_row(s, PHONEAPP_ROW_NUMBER)->label, "Mobile");
  assert_non_null(form_row(s, PHONEAPP_ROW_NUMBER + 3));
  assert_null(form_row(s, PHONEAPP_ROW_NUMBER + 4));
  assert_null(form_row(s, PHONEAPP_ROW_ADD_NUMBER));
  assert_int_equal(strlen(form_row(s, PHONEAPP_ROW_EMAIL)->value.text), 64);
  assert_non_null(form_row(s, PHONEAPP_ROW_ADD_EMAIL));
  assert_int_equal(form_row(s, PHONEAPP_ROW_FAVOURITE)->kind,
                   PNUT_UI_FORM_ROW_KIND_SWITCH);

  assert_int_equal(g_puts, 1);
  assert_string_equal(g_put.first, "Adela");
  assert_int_equal(g_put.numbers_count, 6);
  assert_string_equal(g_put.numbers[5].number, "+10005550105");
  assert_int_equal(g_put.default_number, 5);
  assert_int_equal(g_put.nodes_count, 1);
  assert_string_equal(g_put.nodes[0].mesh, OTHER);
  assert_string_equal(g_put.nodes[0].id, "node-0a1b");
  assert_int_equal(strlen(g_put.emails[0].address), 100);
  assert_int_equal(g_put.revision, 1000);
  assert_int_equal(g_show.screen, PHONEAPP_CONTACT);
  assert_string_equal(g_show.title, "Adela Example");
}

/****************************************************************************
 * Name: test_phoneapp_new
 *
 * Description:
 *   New contact: a name, a number typed into Add number (Mobile, the row
 *   moved down), an address; Back saves it (id 0) and shows it; its Back
 *   goes to the list.
 ****************************************************************************/

static void list_new(void)
{
  option(PHONEAPP_LIST, 1, PHONEAPP_OPT_NEW);
}

static void type_name(void)
{
  text(PHONEAPP_ROW_FIRST, "Ola");
}

static void type_number(void)
{
  text(PHONEAPP_ROW_ADD_NUMBER, "+10005550109");
}

static void type_email(void)
{
  text(PHONEAPP_ROW_ADD_EMAIL, "ola@example.com");
}

static void test_phoneapp_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, list_new },
    { 300, type_name },
    { 350, type_number },
    { 400, type_email },
    { 450, edit_back },
    { 650, contact_back },
    { 850, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  run(steps, 7);
  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  assert_string_equal(s->title, "New contact");
  assert_string_equal(form_row(s, PHONEAPP_ROW_NUMBER)->label, "Mobile");
  assert_string_equal(form_row(s, PHONEAPP_ROW_NUMBER)->value.text,
                      "+10005550109");
  assert_non_null(form_row(s, PHONEAPP_ROW_ADD_NUMBER));
  assert_non_null(form_row(s, PHONEAPP_ROW_EMAIL));
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_put.id, 0);
  assert_string_equal(g_put.first, "Ola");
  assert_int_equal(g_put.numbers_count, 1);
  assert_int_equal(g_put.emails_count, 1);
  assert_string_equal(g_put.emails[0].address, "ola@example.com");
  s = shown(PHONEAPP_CONTACT);
  assert_non_null(s);
  assert_string_equal(s->title, "Ola");
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
  assert_int_equal(g_show.content.list.count, 4);
}

/****************************************************************************
 * Name: test_phoneapp_new_nothing
 *
 * Description:
 *   New with nothing typed: Back saves nothing, the list again.  A number
 *   with no digit is put back as it was.
 ****************************************************************************/

static void type_letters(void)
{
  text(PHONEAPP_ROW_ADD_NUMBER, "call me");
}

static void test_phoneapp_new_nothing(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, list_new },
    { 300, type_letters },
    { 400, edit_back },
    { 600, NULL },
  };

  three_contacts();
  run(steps, 4);
  assert_int_equal(g_puts, 0);
  assert_int_equal(g_nupdates, 1);
  assert_int_equal(g_updates[0].which_change,
                   PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG);
  assert_int_equal(g_updates[0].change.form_row.id,
                   PHONEAPP_ROW_ADD_NUMBER);
  assert_string_equal(g_updates[0].change.form_row.value.text, "");
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
}

/****************************************************************************
 * Name: test_phoneapp_discard
 *
 * Description:
 *   Edit with a change: Discard changes asks first ("Discard your
 *   changes?"); Discard saves nothing and shows the contact.  With no
 *   change, it leaves at once.
 ****************************************************************************/

static void discard(void)
{
  option(PHONEAPP_EDIT, PHONEAPP_ROW_FIRST, PHONEAPP_OPT_DISCARD);
}

static void test_phoneapp_discard(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, type_first },
    { 450, discard },
    { 500, confirm },
    { 700, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  run(steps, 6);
  s = shown(PHONEAPP_SHEET);
  assert_non_null(s);
  assert_string_equal(s->content.confirm.question, "Discard your changes?");
  assert_string_equal(s->content.confirm.confirm, "Discard");
  assert_int_equal(g_puts, 0);
  assert_int_equal(g_show.screen, PHONEAPP_CONTACT);
  assert_string_equal(g_show.title, "Mama");
}

/****************************************************************************
 * Name: test_phoneapp_node_add
 *
 * Description:
 *   New contact, Add node: a page for a key or a link, Next off, the digits
 *   counted as they are typed, Next on with a whole key, the line and Next
 *   sent only as they change; Next puts the node into the contact, by its
 *   mesh, under the names, and Back saves it.  The page opened again for
 *   one more, the same key typed, in a link: not twice.
 ****************************************************************************/

static void open_add_node(void)
{
  input(PHONEAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        PHONEAPP_ROW_ADD_NODE, 0);
}

static void node_part(void)
{
  edited("c3d4 0123 4567", PNUT_UI_EDITED_WHY_PAUSE);
}

static void node_part_same(void)
{
  edited("c3d4 0123 4567 ", PNUT_UI_EDITED_WHY_PAUSE);
}

static void node_whole(void)
{
  edited(KEY_ROWAN, PNUT_UI_EDITED_WHY_PAUSE);
}

static void node_next(void)
{
  edited(ROWAN_SPACED, PNUT_UI_EDITED_WHY_DONE);
}

static void node_next_link(void)
{
  edited("meshcore://contact/add?name=Rowan&public_key=" KEY_ROWAN
         "&type=1", PNUT_UI_EDITED_WHY_DONE);
}

static FAR const char *line_of(int n)
{
  assert_true(n < g_nupdates);
  assert_int_equal(g_updates[n].screen, PHONEAPP_NODE);
  assert_int_equal(g_updates[n].which_change,
                   PNUT_UI_UPDATE_REQUEST_LINE_TAG);
  return g_updates[n].change.line;
}

static void test_phoneapp_node_add(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, list_new },
    { 250, type_name },
    { 300, open_add_node },
    { 400, node_part },
    { 450, node_part_same },
    { 500, node_whole },
    { 550, node_next },
    { 600, open_add_node },
    { 650, node_next_link },
    { 700, edit_back },
    { 900, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_form_row_t *r;

  three_contacts();
  run(steps, 11);

  s = shown(PHONEAPP_NODE);
  assert_non_null(s);
  assert_string_equal(s->title, "Add by key or link");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_EDITOR_TAG);
  assert_true(s->content.editor.live);
  assert_false(s->content.editor.read_only);
  assert_int_equal(s->content.editor.size, 0);
  assert_string_equal(s->middle, "Next");
  assert_true(s->middle_off);
  assert_string_equal(s->content.editor.line,
                      "0 of 64 digits \xc2\xb7 or a meshcore:// link");
  assert_int_equal(g_nupdates, 3);
  assert_string_equal(line_of(0), "12 of 64 digits \xc2\xb7 or a "
                      "meshcore:// link");
  assert_string_equal(line_of(1),
                      "Whole key \xc2\xb7 they need yours too");
  assert_int_equal(g_updates[2].which_change,
                   PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG);
  assert_string_equal(g_updates[2].change.middle.label, "Next");
  assert_false(g_updates[2].change.middle.off);

  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  r = form_row(s, PHONEAPP_ROW_NODE);
  assert_non_null(r);
  assert_ptr_equal(r, &s->content.form.rows[3]);  /* Under Show as (4c) */
  assert_int_equal(r->kind, PNUT_UI_FORM_ROW_KIND_CHOICE);
  assert_string_equal(r->label, "MeshCore node");
  assert_string_equal(r->value.text, ROWAN_SHORT);
  assert_int_equal(s->focus, PHONEAPP_ROW_NODE);
  assert_null(form_row(s, PHONEAPP_ROW_NODE + 1));
  r = form_row(s, PHONEAPP_ROW_ADD_NODE);
  assert_non_null(r);
  assert_int_equal(r->kind, PNUT_UI_FORM_ROW_KIND_CHOICE);
  assert_string_equal(r->label, "Add node");
  assert_string_equal(r->value.text, "MeshCore \xc2\xb7 by key or link");

  assert_int_equal(g_puts, 1);
  assert_string_equal(g_put.first, "Ola");
  assert_int_equal(g_put.nodes_count, 1);
  assert_string_equal(g_put.nodes[0].mesh, PNUT_NODE_MESHCORE);
  assert_string_equal(g_put.nodes[0].id, KEY_ROWAN);
}

/****************************************************************************
 * Name: test_phoneapp_node_wrong
 *
 * Description:
 *   What the line says of a text that is no whole key; Next pressed as the
 *   last digit was deleted: the page again, the text and the cursor as they
 *   were, Next off; Cancel: Edit as it was, with nothing to save.
 ****************************************************************************/

static void node_letters(void)
{
  edited("Rowan", PNUT_UI_EDITED_WHY_PAUSE);
}

static void node_long(void)
{
  edited(KEY_ROWAN "0", PNUT_UI_EDITED_WHY_PAUSE);
}

static void node_link_part(void)
{
  edited("meshcore://contact/add?public_key=c3d40123",
         PNUT_UI_EDITED_WHY_PAUSE);
}

static void node_next_early(void)
{
  edited("c3d40", PNUT_UI_EDITED_WHY_DONE);
}

static void node_cancel(void)
{
  back(PHONEAPP_NODE);
}

static void test_phoneapp_node_wrong(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, list_new },
    { 250, open_add_node },
    { 300, node_letters },
    { 350, node_long },
    { 400, node_link_part },
    { 450, node_next_early },
    { 550, node_cancel },
    { 600, edit_back },
    { 800, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  run(steps, 9);
  assert_int_equal(g_nupdates, 3);
  assert_string_equal(line_of(0), "Not a key: only 0\xe2\x80\x93" "9 and "
                      "A\xe2\x80\x93" "F");
  assert_string_equal(line_of(1), "Key has 65 digits, not 64");
  assert_string_equal(line_of(2),
                      "Not a whole link: its key has 8 digits, not 64");

  s = shown(PHONEAPP_NODE);
  assert_non_null(s);
  assert_true(s->middle_off);
  assert_int_equal(s->content.editor.size, 5);
  assert_int_equal(s->content.editor.cursor, 5);
  assert_string_equal(s->content.editor.line,
                      "5 of 64 digits \xc2\xb7 or a meshcore:// link");
  assert_int_equal(g_puts, 0);
  assert_null(form_row(shown(PHONEAPP_EDIT), PHONEAPP_ROW_NODE));
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
}

/****************************************************************************
 * Name: test_phoneapp_node_change
 *
 * Description:
 *   A node opened from Edit: its key in the page, whole; another key takes
 *   its place, on its mesh.  One changed into a key the contact has already
 *   goes, and Remove takes one off.  A node of a mesh the app does not know
 *   is changed as its id is written, on that mesh.
 ****************************************************************************/

static void open_node(void)
{
  input(PHONEAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, PHONEAPP_ROW_NODE,
        0);
}

static void open_node_2(void)
{
  input(PHONEAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        PHONEAPP_ROW_NODE + 1, 0);
}

static char g_node_was[600];

static void node_look(void)
{
  strcpy(g_node_was, g_written);
}

static void node_other(void)
{
  edited(" node-7 \n", PNUT_UI_EDITED_WHY_DONE);
}

static void node_ilse(void)
{
  edited(KEY_ILSE, PNUT_UI_EDITED_WHY_DONE);
}

static void remove_node(void)
{
  option(PHONEAPP_EDIT, PHONEAPP_ROW_NODE + 1, PHONEAPP_OPT_REMOVE);
}

static void test_phoneapp_node_change(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_first },
    { 250, edit_it },
    { 300, open_node },
    { 350, node_look },
    { 360, node_ilse },
    { 450, open_node_2 },
    { 500, node_other },
    { 600, edit_back },
    { 800, NULL },
  };

  static const struct step_s again[] =
  {
    { 200, open_first },
    { 250, edit_it },
    { 300, open_node },
    { 350, node_ilse },           /* Its third's: the first goes */
    { 450, remove_node },         /* ... and the one that was the third */
    { 550, edit_back },
    { 800, NULL },
  };

  FAR pnut_contacts_contact_t *c;
  FAR const pnut_ui_show_request_t *s;

  c = add_contact("Rowan", "", "+10005550107");
  add_node(c, PNUT_NODE_MESHCORE, KEY_ROWAN);
  add_node(c, OTHER, "node-0a1b");
  run(steps, 9);
  assert_string_equal(g_node_was, ROWAN_SPACED);
  s = shown(PHONEAPP_NODE);
  assert_non_null(s);
  assert_string_equal(s->title, "LoRa node");
  assert_false(s->middle_off);
  assert_string_equal(s->content.editor.line, "");
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_put.nodes_count, 2);
  assert_string_equal(g_put.nodes[0].mesh, PNUT_NODE_MESHCORE);
  assert_string_equal(g_put.nodes[0].id, KEY_ILSE);
  assert_string_equal(g_put.nodes[1].mesh, OTHER);
  assert_string_equal(g_put.nodes[1].id, "node-7");
  assert_string_equal(g_put.numbers[0].number, "+10005550107");

  g_nshows = g_nupdates = 0;
  g_puts = 0;
  c = &g_book[0];
  c->nodes_count = 0;
  add_node(c, PNUT_NODE_MESHCORE, KEY_ROWAN);
  add_node(c, OTHER, "node-0a1b");
  add_node(c, PNUT_NODE_MESHCORE, KEY_ILSE);
  run(again, 7);
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_put.nodes_count, 1);
  assert_string_equal(g_put.nodes[0].mesh, OTHER);
  assert_string_equal(g_put.nodes[0].id, "node-0a1b");
}

/****************************************************************************
 * Name: test_phoneapp_nodes_most
 *
 * Description:
 *   As much as Edit makes: four numbers, two addresses, four nodes; every
 *   one has its row, in a Form and in the contact's Detail, and no Add row
 *   is left.
 ****************************************************************************/

static void test_phoneapp_nodes_most(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_first },
    { 250, edit_it },
    { 300, open_add_node },       /* Not there: nothing opens */
    { 400, NULL },
  };

  FAR pnut_contacts_contact_t *c;
  FAR const pnut_ui_show_request_t *s;
  char id[16];
  int i;

  c = add_contact("Rowan", "Example", "+10005550107");
  strcpy(c->show_as, "Rowan");
  for (i = 0; i < 4; i++)
    {
      snprintf(c->numbers[i].number, sizeof(c->numbers[i].number),
               "+1000555010%d", i);
      snprintf(id, sizeof(id), "node-%d", i);
      add_node(c, OTHER, id);
    }

  c->numbers_count = 4;
  strcpy(c->emails[0].address, "rowan@example.com");
  strcpy(c->emails[1].address, "rowan@example.org");
  c->emails_count = 2;
  run(steps, 4);

  s = shown(PHONEAPP_CONTACT);
  assert_non_null(s);
  assert_int_equal(s->content.detail.items_count, 12);
  assert_string_equal(s->content.detail.items[9].value.text, "node-3");
  assert_string_equal(s->content.detail.items[11].value.text, "Rowan");
  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  assert_int_equal(s->content.form.rows_count, 14);
  assert_string_equal(form_row(s, PHONEAPP_ROW_NODE + 3)->value.text,
                      "node-3");
  assert_null(form_row(s, PHONEAPP_ROW_ADD_NODE));
  assert_null(shown(PHONEAPP_NODE));
}

/****************************************************************************
 * Name: test_phoneapp_node_only
 *
 * Description:
 *   A contact with a node alone: the list says so in the number's place;
 *   on its screen Message is the primary action, off while nothing can
 *   carry one, and Call is offered nowhere; its whole key, in Options, in
 *   lines of 16 digits under its mesh, and Back to the contact.
 ****************************************************************************/

static void middle_contact(void)
{
  input(PHONEAPP_CONTACT, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void show_key(void)
{
  option(PHONEAPP_CONTACT, 0, PHONEAPP_OPT_KEY);
}

static void key_back(void)
{
  strcpy(g_node_was, g_written);
  back(PHONEAPP_KEY);
}

static void test_phoneapp_node_only(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_first },
    { 300, middle_contact },
    { 350, show_key },
    { 450, key_back },
    { 600, NULL },
  };

  FAR pnut_contacts_contact_t *c;
  FAR const pnut_ui_show_request_t *s;

  c = add_contact("", "", NULL);
  strcpy(c->show_as, "Ridge hut");
  add_node(c, PNUT_NODE_MESHCORE, KEY_ROWAN);
  add_node(c, OTHER, "node-0a1b");
  c = add_contact("", "", NULL);
  add_node(c, PNUT_NODE_MESHCORE, KEY_MAMA);
  run(steps, 5);

  s = shown(PHONEAPP_LIST);
  assert_non_null(s);
  assert_string_equal(s->content.list.rows[0].lead, "RH");
  assert_string_equal(s->content.list.rows[0].detail, "LoRa node");
  assert_string_equal(s->content.list.rows[1].lead, "lora");
  assert_string_equal(s->content.list.rows[1].title,
                      "7F3A 0123 \xe2\x80\xa6 89AB");

  s = shown(PHONEAPP_CONTACT);
  assert_non_null(s);
  assert_string_equal(s->middle, "Message");
  assert_true(s->middle_off);
  assert_false(has_option(s, PHONEAPP_OPT_CALL));
  assert_true(has_option(s, PHONEAPP_OPT_KEY));
  assert_string_equal(s->content.detail.items[0].label, "MeshCore node");
  assert_string_equal(s->content.detail.items[0].value.text, ROWAN_SHORT);
  assert_int_equal(s->content.detail.items[0].id, 0);
  assert_string_equal(s->content.detail.items[1].label, "LoRa node");
  assert_int_equal(g_dials, 0);

  s = shown(PHONEAPP_KEY);
  assert_non_null(s);
  assert_string_equal(s->title, "Whole key");
  assert_true(s->content.editor.read_only);
  assert_string_equal(g_node_was,
                      "MeshCore node\n"
                      "C3D4 0123 4567 89AB\nCDEF 0123 4567 89AB\n"
                      "CDEF 0123 4567 89AB\nCDEF 0123 4567 89AB\n\n"
                      "LoRa node\nnode-0a1b");
  assert_int_equal(g_show.screen, PHONEAPP_CONTACT);
}

/****************************************************************************
 * Name: test_phoneapp_kinds
 *
 * Description:
 *   On a number: Change kind (a Choice of four, the current chosen), Make
 *   default (its label says so), Remove; saved as changed, the default
 *   kept on the same number.
 ****************************************************************************/

static void ask_kind(void)
{
  option(PHONEAPP_EDIT, PHONEAPP_ROW_NUMBER, PHONEAPP_OPT_KIND);
}

static void choose_work(void)
{
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CHOICE_MADE,
        PNUT_CONTACTS_NUMBER_KIND_WORK + 1, 0);
}

static void make_default(void)
{
  option(PHONEAPP_EDIT, PHONEAPP_ROW_NUMBER, PHONEAPP_OPT_DEFAULT);
}

static void remove_second(void)
{
  option(PHONEAPP_EDIT, PHONEAPP_ROW_NUMBER + 1, PHONEAPP_OPT_REMOVE);
}

static void test_phoneapp_kinds(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, ask_kind },
    { 450, choose_work },
    { 500, make_default },
    { 550, remove_second },
    { 600, edit_back },
    { 800, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  int i;
  bool found = false;

  three_contacts();
  run(steps, 8);
  s = shown(PHONEAPP_SHEET);
  assert_non_null(s);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_int_equal(s->content.choice.items_count, 4);
  assert_int_equal(s->content.choice.chosen, 1);    /* Mobile */
  assert_string_equal(s->content.choice.items[3].title, "Other");

  /* The Form after Make default: "Work · default" */

  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      s = &g_shows[i];
      if (s->screen == PHONEAPP_EDIT && form_row(s, PHONEAPP_ROW_NUMBER) &&
          strcmp(form_row(s, PHONEAPP_ROW_NUMBER)->label,
                 "Work \xc2\xb7 default") == 0)
        {
          found = true;
        }
    }

  assert_true(found);
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_put.numbers_count, 1);
  assert_int_equal(g_put.numbers[0].kind, PNUT_CONTACTS_NUMBER_KIND_WORK);
  assert_string_equal(g_put.numbers[0].number, "+10005550101");
  assert_int_equal(g_put.default_number, 0);
}

/****************************************************************************
 * Name: test_phoneapp_put_changed
 *
 * Description:
 *   A Put refused CHANGED (changed elsewhere): the revision read again,
 *   and the contact saved over it once.  Refused otherwise: the Form shown
 *   again as typed, "Couldn't save".
 ****************************************************************************/

static void changed_elsewhere(void)
{
  g_book[1].revision = 1500;
}

static void test_phoneapp_put_changed(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 350, changed_elsewhere },
    { 400, type_first },
    { 500, edit_back },
    { 800, NULL },
  };

  three_contacts();
  run(steps, 6);
  assert_int_equal(g_puts, 2);
  assert_int_equal(g_put.revision, 1500);
  assert_string_equal(g_book[1].first, "Adela");
  assert_int_equal(g_show.screen, PHONEAPP_CONTACT);
}

static void test_phoneapp_put_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, type_first },
    { 500, edit_back },
    { 800, NULL },
  };

  three_contacts();
  g_put_fail = PNUT_CONTACTS_ERROR_CODE_STORE;
  g_put_status = PNUT_STATUS_UNAVAILABLE;
  run(steps, 5);
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_show.screen, PHONEAPP_EDIT);
  assert_string_equal(g_show.title, "Couldn\xe2\x80\x99t save");
  assert_string_equal(form_row(&g_show, PHONEAPP_ROW_FIRST)->value.text,
                      "Adela");
}

/****************************************************************************
 * Name: test_phoneapp_recent
 *
 * Description:
 *   Recent: newest first, a missed call bold with the contact's initials,
 *   an unknown number grouped with the phone's icon, a hidden one
 *   "Unknown caller"; the middle softkey the List's Open; Options › Call
 *   back calls back (the fake Telephony); E on a hidden number, its
 *   screen.
 ****************************************************************************/

static void call_back(void)
{
  option(PHONEAPP_RECENT, 102, PHONEAPP_OPT_CALL);
}

static void open_hidden(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_ROW_OPENED, 104, 0);
}

static void test_phoneapp_recent(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, call_back },
    { 300, open_hidden },
    { 500, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_row_t *r;

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 3);
  s = shown(PHONEAPP_RECENT);
  assert_non_null(s);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(s->content.list.count, 4);
  assert_string_equal(s->middle, "");
  assert_false(s->middle_off);
  r = s->content.list.rows;
  assert_string_equal(r[0].title, "Mama");
  assert_string_equal(r[0].lead, "MA");
  assert_true(r[0].initials);
  assert_string_equal(r[0].detail, "Missed");
  assert_true(r[0].unread);
  assert_int_equal(r[0].which_value, PNUT_UI_ROW_AT_TAG);
  assert_int_equal(r[0].value.at, NOW - 60);
  assert_string_equal(r[1].title, "+48 221 234 567");
  assert_string_equal(r[1].lead, "phone");
  assert_false(r[1].initials);
  assert_string_equal(r[1].detail, "Incoming \xc2\xb7 1 min");
  assert_false(r[1].unread);
  assert_string_equal(r[2].detail, "Outgoing \xc2\xb7 4 min");
  assert_string_equal(r[3].title, "Unknown caller");
  assert_true(has_option(s, PHONEAPP_OPT_CLEAR));
  assert_true(has_option(s, PHONEAPP_OPT_FORGET));
  assert_true(has_views(s, PHONEAPP_VIEW_RECENT));
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "+48221234567");
  s = shown(PHONEAPP_NUMBER);
  assert_non_null(s);
  assert_string_equal(s->title, "Unknown caller");
  assert_true(s->middle_off);
  assert_false(has_option(s, PHONEAPP_OPT_ADD));
  assert_true(g_calls_in.hidden);
}

/****************************************************************************
 * Name: test_phoneapp_recent_open
 *
 * Description:
 *   A tap or E on a call of Recent (Enter too, until a List tells them
 *   apart, U-E) opens it and calls no one: a contact's call its contact,
 *   Back to Recent; a number not in contacts its screen.
 ****************************************************************************/

static void open_call_mama(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_ROW_OPENED, 101, 0);
}

static void open_call_number(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_ROW_OPENED, 102, 0);
}

static void test_phoneapp_recent_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_call_mama },
    { 400, contact_back },
    { 600, open_call_number },
    { 800, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 4);
  s = shown(PHONEAPP_CONTACT);
  assert_non_null(s);
  assert_string_equal(s->title, "Mama");
  assert_int_equal(g_show.screen, PHONEAPP_NUMBER);
  assert_string_equal(g_show.title, "+48 221 234 567");
  assert_int_equal(g_dials, 0);
}

/****************************************************************************
 * Name: test_phoneapp_recent_middle
 *
 * Description:
 *   A call's own action (U-E's MIDDLE with the row: Enter, the middle
 *   softkey): calls back; on a hidden number, its screen.
 ****************************************************************************/

static void middle_call(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_MIDDLE, 102, 0);
}

static void middle_hidden(void)
{
  input(PHONEAPP_RECENT, PNUT_UI_INPUT_ACTION_MIDDLE, 104, 0);
}

static void test_phoneapp_recent_middle(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, middle_call },
    { 300, middle_hidden },
    { 500, NULL },
  };

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 3);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "+48221234567");
  assert_int_equal(g_show.screen, PHONEAPP_NUMBER);
  assert_string_equal(g_show.title, "Unknown caller");
}

/****************************************************************************
 * Name: test_phoneapp_number
 *
 * Description:
 *   Options › Open on a number not in contacts: its screen, titled with
 *   the number grouped, the number to call, its last calls with their
 *   times in the owner's zone; Add to contacts: New, the number in it as
 *   Mobile; saved; the contact shown; its Back: Recent.
 ****************************************************************************/

static void open_number(void)
{
  option(PHONEAPP_RECENT, 102, PHONEAPP_OPT_OPEN);
}

static void add_it(void)
{
  option(PHONEAPP_NUMBER, PHONEAPP_ITEM_DIAL, PHONEAPP_OPT_ADD);
}

static void test_phoneapp_number(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_number },
    { 300, add_it },
    { 400, type_name },
    { 450, edit_back },
    { 650, contact_back },
    { 850, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_detail_t *d;
  char when[32];

  three_contacts();
  four_calls();
  add_call("+48221234567", 0, "", PNUT_CONTACTS_CALL_DIRECTION_OUT,
           PNUT_CONTACTS_CALL_RESULT_UNANSWERED, 0, NOW - 3 * 86400);
  strcpy(g_view, "recent");
  run(steps, 6);
  s = shown(PHONEAPP_NUMBER);
  assert_non_null(s);
  assert_string_equal(s->title, "+48 221 234 567");
  assert_string_equal(s->middle, "Call");
  d = &s->content.detail;
  assert_int_equal(d->items_count, 3);
  assert_int_equal(d->items[0].id, PHONEAPP_ITEM_DIAL);
  assert_string_equal(d->items[0].label, "Number");
  assert_string_equal(d->items[0].icon, "phone");
  assert_string_equal(d->items[1].label, "Incoming \xc2\xb7 1 min");
  assert_string_equal(d->items[1].value.text, "13:07");
  assert_string_equal(d->items[2].label, "Outgoing \xc2\xb7 no answer");
  snprintf(when, sizeof(when), "19.09 14:07");
  assert_string_equal(d->items[2].value.text, when);
  assert_string_equal(g_calls_number, "+48221234567");
  assert_true(has_option(s, PHONEAPP_OPT_ADD));

  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  assert_string_equal(form_row(s, PHONEAPP_ROW_NUMBER)->value.text,
                      "+48221234567");
  assert_string_equal(form_row(s, PHONEAPP_ROW_NUMBER)->label, "Mobile");
  assert_int_equal(g_puts, 1);
  assert_string_equal(g_put.first, "Ola");
  assert_string_equal(g_put.numbers[0].number, "+48221234567");
  assert_int_equal(g_show.screen, PHONEAPP_RECENT);
}

/****************************************************************************
 * Name: test_phoneapp_add_back
 *
 * Description:
 *   Add to contacts on Recent, then Back with nothing typed (contacts.md
 *   6: "Done with nothing typed saves nothing"): nothing saved, though the
 *   number is filled in; Recent again.
 ****************************************************************************/

static void add_recent(void)
{
  option(PHONEAPP_RECENT, 102, PHONEAPP_OPT_ADD);
}

static void test_phoneapp_add_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, add_recent },
    { 300, edit_back },
    { 500, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 3);
  s = shown(PHONEAPP_EDIT);
  assert_non_null(s);
  assert_string_equal(form_row(s, PHONEAPP_ROW_NUMBER)->value.text,
                      "+48221234567");
  assert_int_equal(g_puts, 0);
  assert_int_equal(g_show.screen, PHONEAPP_RECENT);
}

/****************************************************************************
 * Name: test_phoneapp_add_back_number
 *
 * Description:
 *   The same from a number's screen: nothing saved, that screen again.
 ****************************************************************************/

static void test_phoneapp_add_back_number(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_number },
    { 300, add_it },
    { 400, edit_back },
    { 600, NULL },
  };

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 4);
  assert_int_equal(g_puts, 0);
  assert_int_equal(g_show.screen, PHONEAPP_NUMBER);
  assert_string_equal(g_show.title, "+48 221 234 567");
}

/****************************************************************************
 * Name: test_phoneapp_forget
 *
 * Description:
 *   Remove from Recent forgets the call at once; Clear all asks first,
 *   then forgets all; Recent read again each time.
 ****************************************************************************/

static void forget_one(void)
{
  option(PHONEAPP_RECENT, 102, PHONEAPP_OPT_FORGET);
}

static void clear_all(void)
{
  option(PHONEAPP_RECENT, 101, PHONEAPP_OPT_CLEAR);
}

static void test_phoneapp_forget(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, forget_one },
    { 400, clear_all },
    { 450, confirm },
    { 700, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  four_calls();
  strcpy(g_view, "recent");
  run(steps, 4);
  assert_int_equal(g_forgets, 2);
  assert_true(g_forget.all);
  s = shown(PHONEAPP_SHEET);
  assert_non_null(s);
  assert_string_equal(s->content.confirm.question, "Clear all calls?");
  assert_string_equal(s->content.confirm.confirm, "Clear");
  assert_int_equal(g_show.screen, PHONEAPP_RECENT);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
}

/****************************************************************************
 * Name: test_phoneapp_views
 *
 * Description:
 *   The header's views: Recent chosen on the list, Contacts on Recent;
 *   the page of rows past the first 20 answered from memory (30
 *   contacts, two Lists).
 ****************************************************************************/

static void to_recent(void)
{
  choose_view(PHONEAPP_LIST, PHONEAPP_VIEW_RECENT);
}

static void to_contacts(void)
{
  choose_view(PHONEAPP_RECENT, PHONEAPP_VIEW_CONTACTS);
}

static void ask_page(void)
{
  page(PHONEAPP_LIST, 20);
}

static void test_phoneapp_views(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, to_recent },
    { 300, to_contacts },
    { 400, ask_page },
    { 600, NULL },
  };

  char first[16];
  int i;

  for (i = 0; i < 30; i++)
    {
      snprintf(first, sizeof(first), "Person%02d", i);
      add_contact(first, "Example", "+10005550100");
    }

  run(steps, 4);
  assert_non_null(shown(PHONEAPP_RECENT));
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
  assert_int_equal(g_show.content.list.count, 30);
  assert_int_equal(g_show.content.list.rows_count, 20);
  assert_int_equal(g_nrows, 1);
  assert_int_equal(g_rows.first, 20);
  assert_int_equal(g_rows.rows_count, 10);
  assert_string_equal(g_rows.rows[9].title, "Person29 Example");
  assert_true(g_lists >= 4);              /* Two pages, twice */
}

/****************************************************************************
 * Name: test_phoneapp_resumed
 *
 * Description:
 *   Started again with its token: the contact it was on; with a tile
 *   naming the other view, that view's first screen instead.
 ****************************************************************************/

static void place_mama(void)
{
  memset(&g_token, 0, sizeof(g_token));
  g_token.bytes[0] = 1;
  g_token.bytes[1] = PHONEAPP_VIEW_CONTACTS;
  g_token.bytes[2] = PHONEAPP_CONTACT;
  g_token.bytes[3] = PHONEAPP_LIST;
  g_token.bytes[4] = 2;
  g_token.size = 13;
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
}

static void test_phoneapp_resumed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, contact_back },
    { 500, NULL },
  };

  three_contacts();
  place_mama();
  run(steps, 2);
  assert_int_equal(g_shows[0].screen, PHONEAPP_CONTACT);
  assert_string_equal(g_shows[0].title, "Mama");
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
}

static void test_phoneapp_resumed_other(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  three_contacts();
  place_mama();
  strcpy(g_view, "dial");
  run(steps, 1);
  assert_int_equal(g_shows[0].screen, PHONEAPP_DIAL);
  assert_null(shown(PHONEAPP_CONTACT));
}

/****************************************************************************
 * Name: test_phoneapp_warm_view
 *
 * Description:
 *   Warm on the list, brought back by the Phone tile: Welcome again with
 *   "dial", then Shown: Dial.  By the tile of the view it is in: its
 *   place (a contact).  In Edit with a change: the Form stays.
 ****************************************************************************/

static void hide(void)
{
  event(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void welcome_dial(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 3;
  ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_OPENED;
  strcpy(ev.kind.welcome.view, "dial");
  push(&ev);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_phoneapp_warm_view(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, hide },
    { 250, welcome_dial },
    { 450, NULL },
  };

  three_contacts();
  run(steps, 3);
  assert_int_equal(g_shows[0].screen, PHONEAPP_LIST);
  assert_int_equal(g_show.screen, PHONEAPP_DIAL);
}

static void welcome_contacts(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 3;
  ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_OPENED;
  strcpy(ev.kind.welcome.view, "contacts");
  push(&ev);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_phoneapp_warm_same(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, hide },
    { 350, welcome_contacts },
    { 550, NULL },
  };

  three_contacts();
  run(steps, 4);
  assert_int_equal(g_show.screen, PHONEAPP_CONTACT);
  assert_string_equal(g_show.title, "Mama");
}

static void test_phoneapp_warm_editing(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, type_first },
    { 450, hide },
    { 500, welcome_dial },
    { 700, NULL },
  };

  three_contacts();
  run(steps, 6);
  assert_int_equal(g_show.screen, PHONEAPP_EDIT);
  assert_string_equal(form_row(&g_show, PHONEAPP_ROW_FIRST)->value.text,
                      "Adela");
  assert_null(shown(PHONEAPP_DIAL));
}

/****************************************************************************
 * Name: test_phoneapp_notified
 *
 * Description:
 *   Started for a missed call's notification: Recent, on that call.
 ****************************************************************************/

static void test_phoneapp_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  four_calls();
  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  g_action_call = 103;
  run(steps, 1);
  assert_int_equal(g_shows[0].screen, PHONEAPP_RECENT);
  assert_int_equal(g_shows[0].focus, 103);
}

/****************************************************************************
 * Name: test_phoneapp_changed
 *
 * Description:
 *   A contact changed elsewhere (the topic's count moves): the list read
 *   again and shown; behind, not until Shown.
 ****************************************************************************/

static void someone_added(void)
{
  add_contact("Kasia", "Example", "+10005550108");
  publish_change(2, 1);
}

static void test_phoneapp_changed(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, someone_added },
    { 400, NULL },
  };

  three_contacts();
  run(steps, 2);
  assert_int_equal(g_show.screen, PHONEAPP_LIST);
  assert_int_equal(g_show.content.list.count, 4);
}

/****************************************************************************
 * Name: test_phoneapp_back_leaves
 *
 * Description:
 *   Back on a view's first screen: the app leaves.
 ****************************************************************************/

static void list_back(void)
{
  back(PHONEAPP_LIST);
}

static void test_phoneapp_back_leaves(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, list_back },
    { 1000, NULL },
  };

  three_contacts();
  run(steps, 2);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_phoneapp_stop_edit
 *
 * Description:
 *   Edit with a change, the app stopped behind (another warm): what was
 *   typed is saved first, as Back would, then it leaves, its place the
 *   contact's screen.  With no change, it leaves at once, nothing put.
 ****************************************************************************/

static void stop(void)
{
  g_stop_shows = g_nshows;
  event(PNUT_UI_EVENT_STOP_TAG);
}

static uint32_t token_contact(void)
{
  FAR const uint8_t *p = g_resume.token.bytes + 4;

  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

static void test_phoneapp_stop_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, type_first },
    { 450, hide },
    { 500, stop },
    { 1000, NULL },
  };

  three_contacts();
  run(steps, 6);
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_put.id, 2);
  assert_string_equal(g_put.first, "Adela");
  assert_string_equal(g_book[1].first, "Adela");
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_leave_puts, 1);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_CONTACT);
  assert_int_equal(token_contact(), 2);
}

static void test_phoneapp_stop_unchanged(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 450, hide },
    { 500, stop },
    { 1000, NULL },
  };

  three_contacts();
  run(steps, 5);
  assert_int_equal(g_puts, 0);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_phoneapp_node_behind
 *
 * Description:
 *   A key half typed, the app behind and brought back by another tile: the
 *   page again, with it.  Told to stop: Edit's changes saved, the key not
 *   finished left out, its place the contact's screen.
 ****************************************************************************/

static void node_leaving(void)
{
  edited("c3d4 0123", PNUT_UI_EDITED_WHY_LEAVING);
  hide();
}

static void node_look_hide(void)
{
  node_look();
  hide();
}

static void test_phoneapp_node_behind(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 250, edit_it },
    { 300, type_first },
    { 350, open_add_node },
    { 400, node_leaving },
    { 500, welcome_dial },
    { 600, node_look_hide },
    { 650, stop },
    { 900, NULL },
  };

  three_contacts();
  run(steps, 9);
  assert_int_equal(g_nupdates, 0);
  assert_string_equal(g_node_was, "c3d4 0123");
  assert_null(shown(PHONEAPP_DIAL));
  assert_int_equal(g_puts, 1);
  assert_string_equal(g_put.first, "Adela");
  assert_int_equal(g_put.nodes_count, 1);
  assert_string_equal(g_put.nodes[0].id, KEY_MAMA);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_leave_puts, 1);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_CONTACT);
  assert_int_equal(token_contact(), 2);
}

/****************************************************************************
 * Name: test_phoneapp_stop_new
 *
 * Description:
 *   New contact with a name, the app stopped: saved, and its place the
 *   new contact's screen, by the id Contacts gave it.
 ****************************************************************************/

static void test_phoneapp_stop_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, list_new },
    { 300, type_name },
    { 450, hide },
    { 500, stop },
    { 1000, NULL },
  };

  three_contacts();
  run(steps, 5);
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_put.id, 0);
  assert_string_equal(g_put.first, "Ola");
  assert_int_equal(g_nbook, 4);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_leave_puts, 1);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_CONTACT);
  assert_int_equal(g_resume.token.bytes[3], PHONEAPP_LIST);
  assert_int_equal(token_contact(), 4);
}

/****************************************************************************
 * Name: test_phoneapp_stop_fails
 *
 * Description:
 *   Saving refused as the app is stopped: it leaves all the same, its
 *   place the contact's screen; nothing shown.
 ****************************************************************************/

static void test_phoneapp_stop_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, type_first },
    { 450, hide },
    { 500, stop },
    { 1000, NULL },
  };

  three_contacts();
  g_put_fail = PNUT_CONTACTS_ERROR_CODE_STORE;
  g_put_status = PNUT_STATUS_UNAVAILABLE;
  run(steps, 6);
  assert_int_equal(g_puts, 1);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_leave_puts, 1);
  assert_int_equal(g_nshows, g_stop_shows);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_CONTACT);
  assert_int_equal(token_contact(), 2);
}

/****************************************************************************
 * Name: test_phoneapp_stop_saving
 *
 * Description:
 *   Back (saving) and Stop at once: one Put, then one Leave.
 ****************************************************************************/

static void back_stop(void)
{
  back(PHONEAPP_EDIT);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void test_phoneapp_stop_saving(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 400, type_first },
    { 500, back_stop },
    { 1000, NULL },
  };

  three_contacts();
  run(steps, 5);
  assert_int_equal(g_puts, 1);
  assert_string_equal(g_book[1].first, "Adela");
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_leave_puts, 1);
  assert_int_equal(token_contact(), 2);
}

/****************************************************************************
 * Name: test_phoneapp_stop_changed
 *
 * Description:
 *   Saving as the app is stopped refused CHANGED (changed elsewhere): its
 *   revision read again, saved over it once, then the app leaves.
 ****************************************************************************/

static void test_phoneapp_stop_changed(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 300, edit_it },
    { 350, changed_elsewhere },
    { 400, type_first },
    { 450, hide },
    { 500, stop },
    { 1000, NULL },
  };

  three_contacts();
  run(steps, 7);
  assert_int_equal(g_puts, 2);
  assert_int_equal(g_put.revision, 1500);
  assert_string_equal(g_book[1].first, "Adela");
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_leave_puts, 2);
  assert_int_equal(g_nshows, g_stop_shows);
  assert_int_equal(token_contact(), 2);
}

/****************************************************************************
 * Name: test_phoneapp_stop_add
 *
 * Description:
 *   Add to contacts with nothing typed, the app stopped behind: nothing
 *   saved, it leaves at once showing nothing, its place Recent.
 ****************************************************************************/

static void test_phoneapp_stop_add(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, add_recent },
    { 300, hide },
    { 400, stop },
    { 900, NULL },
  };

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 4);
  assert_int_equal(g_puts, 0);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_nshows, g_stop_shows);
  assert_int_equal(g_resume.token.bytes[2], PHONEAPP_RECENT);
}

/* The events after this from the developer shell's keys, or a person's */

static void shell_keys(void)
{
  g_injected = true;
}

static void own_keys(void)
{
  g_injected = false;
}

/****************************************************************************
 * Name: test_phoneapp_injected_typed
 *
 * Description:
 *   A number typed on Dial and submitted from the developer shell's keys
 *   is not called; the same by hand is.
 ****************************************************************************/

static void typed_seen(void)
{
  g_rows_seen[0] = g_dials;
  own_keys();
}

static void test_phoneapp_injected_typed(void **state)
{
  static const struct step_s steps[] =
  {
    { 150, shell_keys },
    { 200, call_typed },
    { 300, typed_seen },
    { 400, call_typed },
    { 600, NULL },
  };

  strcpy(g_view, "dial");
  run(steps, 5);
  assert_int_equal(g_rows_seen[0], 0);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "5550199");
}

/****************************************************************************
 * Name: test_phoneapp_injected_emergency_held
 *
 * Description:
 *   112 submitted held from the developer shell's keys while a call is
 *   under way: nothing is dialled, and the call under way is not hung up,
 *   then or later.
 ****************************************************************************/

static void injected_in_call(void)
{
  g_in_call = true;
  publish_call(5, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  g_injected = true;
  dial_held("112", PHONEAPP_ROW_CALL);
}

static void injected_call_ended(void)
{
  publish_call(5, PNUT_TELEPHONY_CALL_STATE_ENDED);
}

static void test_phoneapp_injected_emergency_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, injected_in_call },
    { 500, injected_call_ended },
    { 900, NULL },
  };

  strcpy(g_view, "dial");
  run(steps, 3);
  assert_int_equal(g_dials, 0);
  assert_int_equal(g_hang_ups, 0);
}

/****************************************************************************
 * Name: test_phoneapp_injected_confirm
 *
 * Description:
 *   112 from Recent, asked by hand ("Call 112?"), confirmed from the
 *   developer shell's keys: not called, and no longer asked; asked and
 *   confirmed by hand afterwards, called.
 ****************************************************************************/

static void injected_confirm(void)
{
  g_injected = true;
  input(PHONEAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void injected_confirm_none(void)
{
  g_rows_seen[0] = g_dials;
  g_injected = false;
  row_ask();
}

static void test_phoneapp_injected_confirm(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, row_ask },
    { 400, injected_confirm },
    { 500, injected_confirm_none },
    { 600, row_confirm },
    { 800, NULL },
  };

  four_calls_112();
  strcpy(g_view, "recent");
  run(steps, 5);
  assert_int_equal(g_rows_seen[0], 0);
  assert_non_null(shown(PHONEAPP_SHEET));
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "112");
}

/****************************************************************************
 * Name: test_phoneapp_injected_recent_middle
 *
 * Description:
 *   A Recent call's own action (MIDDLE), and Options › Call, from the
 *   developer shell's keys: not called back; the same action by hand
 *   then calls back.
 ****************************************************************************/

static void injected_option_call(void)
{
  option(PHONEAPP_RECENT, 102, PHONEAPP_OPT_CALL);
}

static void test_phoneapp_injected_recent_middle(void **state)
{
  static const struct step_s steps[] =
  {
    { 150, shell_keys },
    { 200, middle_call },
    { 300, injected_option_call },
    { 400, typed_seen },
    { 500, middle_call },
    { 700, NULL },
  };

  three_contacts();
  four_calls();
  strcpy(g_view, "recent");
  run(steps, 6);
  assert_int_equal(g_rows_seen[0], 0);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "+48221234567");
}

/****************************************************************************
 * Name: test_phoneapp_injected_contact_call
 *
 * Description:
 *   A contact's number opened (ROW_OPENED) from the developer shell's
 *   keys: not called; opened by hand then, called.
 ****************************************************************************/

static void test_phoneapp_injected_contact_call(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, open_mama },
    { 250, shell_keys },
    { 300, call_home },
    { 400, typed_seen },
    { 500, call_home },
    { 700, NULL },
  };

  three_contacts();
  run(steps, 6);
  assert_non_null(shown(PHONEAPP_CONTACT));
  assert_int_equal(g_rows_seen[0], 0);
  assert_int_equal(g_dials, 1);
  assert_string_equal(g_dialed, "+10005550101");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_phoneapp_words),
    cmocka_unit_test_setup_teardown(test_phoneapp_contacts, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_dial_tile, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_dial_match, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_dial_call, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_dial_cant, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_dial_emergency_off, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_typed_contact,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_contact,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_row, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_left, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_in_call, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_injected_typed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_injected_emergency_held,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_injected_confirm, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_injected_recent_middle,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_injected_contact_call,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_refused, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_hang_up_refused,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_emergency_refused_recent,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_dial_place, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_contact, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_no_number, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_favourite, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_edit_whole, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_new_nothing, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_discard, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_kinds, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_node_add, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_node_wrong, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_node_change, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_nodes_most, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_node_only, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_node_behind, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_put_changed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_put_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_recent, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_recent_open, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_recent_middle, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_number, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_add_back, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_add_back_number, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_forget, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_views, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_resumed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_resumed_other, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_warm_view, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_warm_same, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_warm_editing, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_notified, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_changed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_back_leaves, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_edit, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_unchanged, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_new, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_saving, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_changed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phoneapp_stop_add, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("phoneapp", tests, NULL, NULL);
}
