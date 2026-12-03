/****************************************************************************
 * pnut-os/tests/unit/test_contacts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Contacts (RFC 0038) through its interface: each call, the topic told,
 * all of it the same after a restart; calls ended kept, named by their
 * contact, a missed one told; Dial's rows and a number's calls; who may.
 * Only made-up names and numbers.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "contacts.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct ctt_s;
typedef void (*ctt_step_t)(FAR struct ctt_s *t);

struct ctt_s
{
  FAR struct pnut_loop_s *loop;
  struct contacts_s contacts;
  struct pnut_module_s module;
  struct pnut_contacts_client_s client;
  struct pnut_contacts_change_reader_s changes;
  char dir[64];
  char store[80];

  /* The script: each step asks, and its answer leads to the next */

  FAR const ctt_step_t *steps;
  int step;
  bool asked;

  /* What came back */

  int status;
  uint32_t code;
  pnut_contacts_page_t page;
  pnut_contacts_contact_t contact;
  pnut_contacts_put_t put;
  pnut_contacts_match_t match;
  pnut_contacts_calls_t calls;
  int changes_seen;
  pnut_contacts_change_t change;

  /* Ids kept between steps and runs */

  uint32_t a;
  uint32_t b;
  int64_t revision;
  uint32_t call;

  /* Missed calls told */

  int missed;
  uint32_t missed_call;
  uint32_t missed_contact;
  char missed_name[CSTORE_NAME_MAX];
  char missed_number[CSTORE_NUMBER_MAX];

  /* A fake Service states, when asked for: who it says calls */

  bool states;
  struct pnut_module_s states_module;
  struct pnut_services_server_s states_server;
  char who[64];
  bool who_shell;
  int who_status;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void ctt_next(FAR struct ctt_s *t)
{
  t->step++;
  if (t->steps[t->step] == NULL)
    {
      pnut_loop_stop(t->loop, 0);
      return;
    }

  t->steps[t->step](t);
}

/* Answers: kept, and the script goes on */

static void ctt_got(FAR struct ctt_s *t, int status,
                    FAR const pnut_error_t *err)
{
  t->status = status;
  t->code   = err != NULL ? err->code : 0;
  ctt_next(t);
}

static void ctt_page_done(FAR struct pnut_contacts_client_s *client,
                          int status, FAR const pnut_contacts_page_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  memset(&t->page, 0, sizeof(t->page));
  if (out != NULL)
    {
      t->page = *out;
    }

  ctt_got(t, status, err);
}

static void ctt_get_done(FAR struct pnut_contacts_client_s *client,
                         int status, FAR const pnut_contacts_contact_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  memset(&t->contact, 0, sizeof(t->contact));
  if (out != NULL)
    {
      t->contact = *out;
    }

  ctt_got(t, status, err);
}

static void ctt_put_done(FAR struct pnut_contacts_client_s *client,
                         int status, FAR const pnut_contacts_put_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  memset(&t->put, 0, sizeof(t->put));
  if (out != NULL)
    {
      t->put = *out;
    }

  ctt_got(t, status, err);
}

static void ctt_match_done(FAR struct pnut_contacts_client_s *client,
                           int status, FAR const pnut_contacts_match_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  memset(&t->match, 0, sizeof(t->match));
  if (out != NULL)
    {
      t->match = *out;
    }

  ctt_got(t, status, err);
}

static void ctt_calls_done(FAR struct pnut_contacts_client_s *client,
                           int status, FAR const pnut_contacts_calls_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  memset(&t->calls, 0, sizeof(t->calls));
  if (out != NULL)
    {
      t->calls = *out;
    }

  ctt_got(t, status, err);
}

static void ctt_done(FAR struct pnut_contacts_client_s *client, int status,
                     FAR const pnut_contacts_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  ctt_got(arg, status, err);
}

/* Questions */

static void ctt_put(FAR struct ctt_s *t, uint32_t id, int64_t revision,
                    FAR const char *show_as, FAR const char *number,
                    bool favourite)
{
  static pnut_contacts_contact_t in;

  memset(&in, 0, sizeof(in));
  in.id        = id;
  in.revision  = revision;
  in.favourite = favourite;
  strlcpy(in.show_as, show_as, sizeof(in.show_as));
  if (number != NULL)
    {
      in.numbers_count = 1;
      strlcpy(in.numbers[0].number, number, sizeof(in.numbers[0].number));
    }

  assert_int_equal(pnut_contacts_put(&t->client, &in, 0, ctt_put_done, t),
                   0);
}

/* A contact of two numbers, the first its default */

static void ctt_put2(FAR struct ctt_s *t, FAR const char *show_as,
                     FAR const char *first, FAR const char *second)
{
  static pnut_contacts_contact_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.show_as, show_as, sizeof(in.show_as));
  in.numbers_count = 2;
  strlcpy(in.numbers[0].number, first, sizeof(in.numbers[0].number));
  strlcpy(in.numbers[1].number, second, sizeof(in.numbers[1].number));
  assert_int_equal(pnut_contacts_put(&t->client, &in, 0, ctt_put_done, t),
                   0);
}

static void ctt_list(FAR struct ctt_s *t)
{
  pnut_contacts_list_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_contacts_list(&t->client, &in, 0, ctt_page_done,
                                      t), 0);
}

static void ctt_get(FAR struct ctt_s *t, uint32_t id)
{
  pnut_contacts_get_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = id;
  assert_int_equal(pnut_contacts_get(&t->client, &in, 0, ctt_get_done, t),
                   0);
}

static void ctt_match(FAR struct ctt_s *t, FAR const char *number)
{
  pnut_contacts_match_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, number, sizeof(in.number));
  assert_int_equal(pnut_contacts_match(&t->client, &in, 0, ctt_match_done,
                                       t), 0);
}

static void ctt_part(FAR struct ctt_s *t, FAR const char *digits)
{
  pnut_contacts_match_part_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.digits, digits, sizeof(in.digits));
  assert_int_equal(pnut_contacts_match_part(&t->client, &in, 0,
                                            ctt_page_done, t), 0);
}

static void ctt_delete(FAR struct ctt_s *t, uint32_t id)
{
  pnut_contacts_delete_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = id;
  assert_int_equal(pnut_contacts_delete(&t->client, &in, 0, ctt_done, t),
                   0);
}

static void ctt_calls(FAR struct ctt_s *t)
{
  pnut_contacts_calls_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_contacts_calls(&t->client, &in, 0, ctt_calls_done,
                                       t), 0);
}

static void ctt_calls_of(FAR struct ctt_s *t, FAR const char *number,
                         bool hidden)
{
  pnut_contacts_calls_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, number, sizeof(in.number));
  in.hidden = hidden;
  assert_int_equal(pnut_contacts_calls(&t->client, &in, 0, ctt_calls_done,
                                       t), 0);
}

static void ctt_forget(FAR struct ctt_s *t, uint32_t call, bool all)
{
  pnut_contacts_forget_request_t in;

  memset(&in, 0, sizeof(in));
  in.call = call;
  in.all  = all;
  assert_int_equal(pnut_contacts_forget_call(&t->client, &in, 0, ctt_done,
                                             t), 0);
}

/* A call ended, as Telephony's topic will tell it */

static void ctt_ended(FAR struct ctt_s *t, FAR const char *number,
                      int direction, int result, int64_t began)
{
  pnut_contacts_call_t call;

  memset(&call, 0, sizeof(call));
  strlcpy(call.number, number, sizeof(call.number));
  call.direction = direction;
  call.result    = result;
  call.began     = began;
  call.seconds   = result == PNUT_CONTACTS_CALL_RESULT_ANSWERED ? 75 : 0;
  call.contact   = 12345;         /* Contacts' to give: not taken */
  assert_int_equal(contacts_call(&t->contacts, &call), 0);
}

/* The life: contacts put, listed, got, replaced, matched, deleted */

static void life_1(FAR struct ctt_s *t)
{
  ctt_put(t, 0, 0, "Mama", "+48 600 000 002", true);
}

static void life_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->put.id;
  assert_true(t->a > 0);
  ctt_put(t, 0, 0, "Ada Example", "600 000 001", false);
}

static void life_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->b = t->put.id;
  assert_true(t->b > t->a);
  ctt_list(t);
}

static void life_4(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.count, 2);
  assert_int_equal(t->page.rows_count, 2);
  assert_false(t->page.more);
  assert_int_equal(t->page.rows[0].id, t->a);
  assert_true(t->page.rows[0].favourite);
  assert_string_equal(t->page.rows[0].name, "Mama");
  assert_string_equal(t->page.rows[0].number, "+48 600 000 002");
  assert_int_equal(t->page.rows[1].id, t->b);
  ctt_get(t, t->b);
}

static void life_5(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->contact.id, t->b);
  assert_string_equal(t->contact.show_as, "Ada Example");
  assert_int_equal(t->contact.numbers_count, 1);
  assert_true(t->contact.revision > 0);
  assert_true(t->contact.uid[0] != '\0');
  t->revision = t->contact.revision;
  ctt_put(t, t->b, t->revision, "Ada", "600 000 001", false);
}

static void life_6(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->put.id, t->b);
  assert_true(t->put.revision > t->revision);

  /* From the revision before: refused */

  ctt_put(t, t->b, t->revision, "Stale", "600 000 001", false);
}

static void life_7(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_INVALID);
  assert_int_equal(t->code, PNUT_CONTACTS_ERROR_CODE_CHANGED);
  ctt_match(t, "+48600000001");
}

static void life_8(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->match.id, t->b);
  assert_string_equal(t->match.name, "Ada");
  assert_false(t->match.more);
  ctt_match(t, "+48 600 000 999");
}

static void life_9(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->match.id, 0);
  ctt_delete(t, t->a);
}

static void life_10(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  ctt_get(t, t->a);
}

static void life_11(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(t->code, PNUT_CONTACTS_ERROR_CODE_NOT_FOUND);
  ctt_put(t, 0, 0, "", NULL, false);
}

static void life_12(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_INVALID);
  assert_int_equal(t->code, PNUT_CONTACTS_ERROR_CODE_INVALID);
  ctt_delete(t, t->a);
}

static void life_13(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
  ctt_next(t);
}

static const ctt_step_t g_life[] =
{
  life_1, life_2, life_3, life_4, life_5, life_6, life_7, life_8, life_9,
  life_10, life_11, life_12, life_13, NULL
};

/* Again, after a restart: the same, and a's id not given again */

static void again_1(FAR struct ctt_s *t)
{
  ctt_list(t);
}

static void again_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.rows_count, 1);
  assert_int_equal(t->page.rows[0].id, t->b);
  assert_string_equal(t->page.rows[0].name, "Ada");
  ctt_get(t, t->b);
}

static void again_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_string_equal(t->contact.show_as, "Ada");
  ctt_put(t, 0, 0, "Nowa", "+48 600 000 003", false);
}

static void again_4(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_true(t->put.id > t->b);
  ctt_next(t);
}

static const ctt_step_t g_again[] =
{
  again_1, again_2, again_3, again_4, NULL
};

/* Calls: kept from Telephony's end of a call, named by their contact,
 * the missed ones told; one forgotten, one not there
 */

static void calls_1(FAR struct ctt_s *t)
{
  ctt_put(t, 0, 0, "Ola", "+48 600 000 011", false);
}

static void calls_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->put.id;

  /* Queued ahead of Calls: kept by the time it answers */

  ctt_ended(t, "600000011", PNUT_CONTACTS_CALL_DIRECTION_IN,
            PNUT_CONTACTS_CALL_RESULT_MISSED, 1796083200);
  ctt_ended(t, "+48 600 000 077", PNUT_CONTACTS_CALL_DIRECTION_OUT,
            PNUT_CONTACTS_CALL_RESULT_UNANSWERED, 1796083300);
  ctt_ended(t, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
            PNUT_CONTACTS_CALL_RESULT_ANSWERED, 1796083400);
  ctt_calls(t);
}

static void calls_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->calls.calls_count, 3);
  assert_false(t->calls.more);
  assert_int_equal(t->calls.calls[0].seconds, 75);
  assert_int_equal(t->calls.calls[0].contact, 0);
  assert_string_equal(t->calls.calls[1].number, "+48 600 000 077");
  assert_string_equal(t->calls.calls[1].name, "");
  assert_int_equal(t->calls.calls[2].contact, t->a);
  assert_string_equal(t->calls.calls[2].name, "Ola");
  assert_int_equal(t->calls.calls[2].result,
                   PNUT_CONTACTS_CALL_RESULT_MISSED);
  assert_int_equal(t->calls.calls[2].began, 1796083200);

  assert_int_equal(t->missed, 1);
  assert_int_equal(t->missed_call, t->calls.calls[2].id);
  assert_int_equal(t->missed_contact, t->a);
  assert_string_equal(t->missed_name, "Ola");
  assert_string_equal(t->missed_number, "600000011");

  /* The unknown number added as a contact: named now */

  t->call = t->calls.calls[1].id;
  ctt_put(t, 0, 0, "Kurier", "600000077", false);
}

static void calls_4(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->b = t->put.id;
  ctt_calls(t);
}

static void calls_5(FAR struct ctt_s *t)
{
  assert_int_equal(t->calls.calls[1].contact, t->b);
  assert_string_equal(t->calls.calls[1].name, "Kurier");
  ctt_forget(t, t->call, false);
}

static void calls_6(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  ctt_forget(t, t->call, false);
}

static void calls_7(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
  ctt_calls(t);
}

static void calls_8(FAR struct ctt_s *t)
{
  assert_int_equal(t->calls.calls_count, 2);
  ctt_next(t);
}

static const ctt_step_t g_calls[] =
{
  calls_1, calls_2, calls_3, calls_4, calls_5, calls_6, calls_7, calls_8,
  NULL
};

/* After a restart: the two left; then all forgotten */

static void forget_1(FAR struct ctt_s *t)
{
  ctt_calls(t);
}

static void forget_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->calls.calls_count, 2);
  assert_string_equal(t->calls.calls[1].name, "Ola");
  ctt_forget(t, 0, true);
}

static void forget_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  ctt_calls(t);
}

static void forget_4(FAR struct ctt_s *t)
{
  assert_int_equal(t->calls.calls_count, 0);
  ctt_next(t);
}

static const ctt_step_t g_forget[] =
{
  forget_1, forget_2, forget_3, forget_4, NULL
};

/* Dial's rows and a number's screen: contacts by the digits typed, each
 * with the number that holds them; one number's calls, however it came,
 * and the hidden ones; a number of no digit refused
 */

static void part_1(FAR struct ctt_s *t)
{
  ctt_put(t, 0, 0, "Mama", "600 000 002", true);
}

static void part_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->put.id;
  ctt_put2(t, "Bolek", "22 100 00 01", "+48 609 876 543");
}

static void part_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->b = t->put.id;
  ctt_part(t, "60");
}

static void part_4(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.count, 2);
  assert_int_equal(t->page.rows_count, 2);
  assert_false(t->page.more);
  assert_int_equal(t->page.rows[0].id, t->a);
  assert_string_equal(t->page.rows[0].number, "600 000 002");
  assert_int_equal(t->page.rows[1].id, t->b);
  assert_string_equal(t->page.rows[1].name, "Bolek");
  assert_string_equal(t->page.rows[1].number, "+48 609 876 543");

  ctt_ended(t, "609876543", PNUT_CONTACTS_CALL_DIRECTION_IN,
            PNUT_CONTACTS_CALL_RESULT_MISSED, 1796083200);
  ctt_ended(t, "+48 600 000 077", PNUT_CONTACTS_CALL_DIRECTION_OUT,
            PNUT_CONTACTS_CALL_RESULT_UNANSWERED, 1796083300);
  ctt_ended(t, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
            PNUT_CONTACTS_CALL_RESULT_ANSWERED, 1796083400);
  ctt_ended(t, "+48 609 876 543", PNUT_CONTACTS_CALL_DIRECTION_OUT,
            PNUT_CONTACTS_CALL_RESULT_ANSWERED, 1796083500);
  ctt_calls_of(t, "0048 609 876 543", false);
}

static void part_5(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->calls.calls_count, 2);
  assert_false(t->calls.more);
  assert_string_equal(t->calls.calls[0].number, "+48 609 876 543");
  assert_string_equal(t->calls.calls[1].number, "609876543");
  assert_int_equal(t->calls.calls[0].contact, t->b);
  assert_string_equal(t->calls.calls[1].name, "Bolek");
  ctt_calls_of(t, "", true);
}

static void part_6(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->calls.calls_count, 1);
  assert_string_equal(t->calls.calls[0].number, "");
  ctt_calls_of(t, "abc", false);
}

static void part_7(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_INVALID);
  assert_int_equal(t->code, PNUT_CONTACTS_ERROR_CODE_INVALID);
  ctt_part(t, "+48");
}

static void part_8(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.count, 0);
  assert_int_equal(t->page.rows_count, 0);
  ctt_next(t);
}

static const ctt_step_t g_part[] =
{
  part_1, part_2, part_3, part_4, part_5, part_6, part_7, part_8, NULL
};

/* After a restart: the second number read from its file again; the
 * number's calls kept
 */

static void part_again_1(FAR struct ctt_s *t)
{
  ctt_part(t, "9876");
}

static void part_again_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->page.rows_count, 1);
  assert_int_equal(t->page.rows[0].id, t->b);
  assert_string_equal(t->page.rows[0].number, "+48 609 876 543");
  ctt_calls_of(t, "609876543", false);
}

static void part_again_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_int_equal(t->calls.calls_count, 2);
  ctt_next(t);
}

static const ctt_step_t g_part_again[] =
{
  part_again_1, part_again_2, part_again_3, NULL
};

/* Who may, as Service states names the caller: Messages reads and may
 * not write; another app nothing; the system UI writes; Phone reads; the
 * developer's shell deletes; a caller Service states does not know
 * nothing; Dial's rows read by Messages, refused another app
 */

static void ctt_as(FAR struct ctt_s *t, FAR const char *who, bool shell)
{
  strlcpy(t->who, who, sizeof(t->who));
  t->who_shell  = shell;
  t->who_status = PNUT_STATUS_OK;
}

static void who_1(FAR struct ctt_s *t)
{
  ctt_as(t, "org.pnut.messages", false);
  ctt_list(t);
}

static void who_2(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  ctt_put(t, 0, 0, "Ada", "600 000 001", false);
}

static void who_3(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  assert_int_equal(t->code, PNUT_CONTACTS_ERROR_CODE_DENIED);
  ctt_as(t, "org.example.notes", false);
  ctt_match(t, "600 000 001");
}

static void who_4(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  ctt_as(t, "ui", false);
  ctt_put(t, 0, 0, "Ada", "600 000 001", false);
}

static void who_5(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  t->a = t->put.id;
  ctt_as(t, "org.pnut.phone", false);
  ctt_get(t, t->a);
}

static void who_6(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  assert_string_equal(t->contact.show_as, "Ada");
  ctt_as(t, "", false);
  t->who_status = PNUT_STATUS_NOTFOUND;
  ctt_list(t);
}

static void who_7(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  ctt_as(t, "", true);
  ctt_delete(t, t->a);
}

static void who_8(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  ctt_as(t, "org.pnut.messages", false);
  ctt_part(t, "600");
}

static void who_9(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
  ctt_as(t, "org.example.notes", false);
  ctt_part(t, "600");
}

static void who_10(FAR struct ctt_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_DENIED);
  ctt_next(t);
}

static const ctt_step_t g_who[] =
{
  who_1, who_2, who_3, who_4, who_5, who_6, who_7, who_8, who_9, who_10,
  NULL
};

/* The fake Service states: Who alone */

static void ctt_who(FAR struct pnut_services_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_services_who_request_t *in,
                    FAR void *arg)
{
  FAR struct ctt_s *t = arg;
  pnut_services_who_reply_t out;

  if (t->who_status != PNUT_STATUS_OK)
    {
      pnut_services_fail(server, req, t->who_status, 0, "no such task");
      return;
    }

  memset(&out, 0, sizeof(out));
  strlcpy(out.name, t->who, sizeof(out.name));
  out.shell = t->who_shell;
  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_ctt_states =
{
  .who = ctt_who,
};

static int ctt_states_start(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct ctt_s *t = (FAR struct ctt_s *)
    ((FAR uint8_t *)module - offsetof(struct ctt_s, states_module));

  assert_int_equal(pnut_services_serve(loop, "test-states", 0,
                                       &g_ctt_states, t,
                                       &t->states_server), 0);
  pnut_module_ready(module);
  return 0;
}

static void ctt_states_stop(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct ctt_s *t = (FAR struct ctt_s *)
    ((FAR uint8_t *)module - offsetof(struct ctt_s, states_module));

  pnut_services_close(&t->states_server);
}

/* The harness */

static void ctt_change(FAR struct pnut_contacts_change_reader_s *reader,
                       FAR const pnut_contacts_change_t *msg, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  t->change = *msg;
  t->changes_seen++;
}

static void ctt_missed(FAR void *arg, FAR const struct contacts_missed_s *m)
{
  FAR struct ctt_s *t = arg;

  t->missed++;
  t->missed_call    = m->call;
  t->missed_contact = m->contact;
  strlcpy(t->missed_name, m->name, sizeof(t->missed_name));
  strlcpy(t->missed_number, m->number, sizeof(t->missed_number));
}

static void ctt_state(FAR struct pnut_contacts_client_s *client,
                      bool connected, FAR void *arg)
{
  FAR struct ctt_s *t = arg;

  if (connected && !t->asked)
    {
      t->asked = true;
      t->step  = -1;
      ctt_next(t);
    }
}

static int ctt_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct ctt_s *t = (FAR struct ctt_s *)
    ((FAR uint8_t *)module - offsetof(struct ctt_s, module));

  assert_int_equal(pnut_contacts_change_subscribe(loop, ctt_change, t,
                                                  &t->changes), 0);
  assert_int_equal(pnut_contacts_connect(loop, CONTACTS_SERVICE, ctt_state,
                                         t, &t->client), 0);
  pnut_module_ready(module);
  return 0;
}

static void ctt_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct ctt_s *t = (FAR struct ctt_s *)
    ((FAR uint8_t *)module - offsetof(struct ctt_s, module));

  pnut_contacts_disconnect(&t->client);
  pnut_contacts_change_unsubscribe(&t->changes);
}

static void ctt_timeout(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* One run of the program: Contacts and the script's module */

static int ctt_run(FAR struct ctt_s *t, FAR const ctt_step_t *steps)
{
  struct pnut_loop_config_s config;
  struct contacts_config_s cconfig;
  int ret;

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  if (t->states)
    {
      memset(&t->states_module, 0, sizeof(t->states_module));
      t->states_module.name  = "states";
      t->states_module.start = ctt_states_start;
      t->states_module.stop  = ctt_states_stop;
      assert_int_equal(pnut_module_add(t->loop, &t->states_module), 0);
    }

  memset(&cconfig, 0, sizeof(cconfig));
  cconfig.dir        = t->store;
  cconfig.country    = "48";
  cconfig.services   = t->states ? "test-states" : NULL;
  cconfig.missed     = ctt_missed;
  cconfig.missed_arg = t;
  cconfig.retry      = 100;
  contacts_init(&t->contacts, &cconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->contacts.module), 0);

  memset(&t->module, 0, sizeof(t->module));
  t->module.name  = "test";
  t->module.start = ctt_start;
  t->module.stop  = ctt_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  t->steps = steps;
  t->asked = false;
  pnut_timer_start(t->loop, 10000, 0, ctt_timeout, NULL, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  contacts_deinit(&t->contacts);
  return ret;
}

static FAR struct ctt_s *ctt_new(void)
{
  static int n;
  FAR struct ctt_s *t = calloc(1, sizeof(*t));
  char cmd[96];

  assert_non_null(t);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-contacts-%d-%d",
           (int)getpid(), n++);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  assert_int_equal(system(cmd), 0);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  snprintf(t->store, sizeof(t->store), "%s/store", t->dir);
  return t;
}

static void ctt_free(FAR struct ctt_s *t)
{
  char cmd[96];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  assert_int_equal(system(cmd), 0);
  free(t);
}

/****************************************************************************
 * Name: test_contacts_life
 *
 * Description:
 *   Contacts put, listed, got, replaced, matched and deleted through the
 *   interface; a stale revision, a missing contact and an empty one
 *   refused; the topic told; the same after a restart, ids not given
 *   again.
 *
 ****************************************************************************/

static void test_contacts_life(void **state)
{
  FAR struct ctt_s *t = ctt_new();

  assert_int_equal(ctt_run(t, g_life), 0);
  assert_true(t->changes_seen >= 1);
  assert_true(t->change.contacts >= 4);

  t->changes_seen = 0;
  assert_int_equal(ctt_run(t, g_again), 0);
  assert_true(t->changes_seen >= 1);
  ctt_free(t);
}

/****************************************************************************
 * Name: test_contacts_calls
 *
 * Description:
 *   Calls ended kept in order, named by the contact their number is,
 *   then or now; the missed one told with its contact's name; one
 *   forgotten, then all, after a restart.
 *
 ****************************************************************************/

static void test_contacts_calls(void **state)
{
  FAR struct ctt_s *t = ctt_new();

  assert_int_equal(ctt_run(t, g_calls), 0);
  assert_true(t->change.calls >= 4);
  assert_int_equal(ctt_run(t, g_forget), 0);
  assert_int_equal(t->missed, 1);
  ctt_free(t);
}

/****************************************************************************
 * Name: test_contacts_part
 *
 * Description:
 *   MatchPart and Calls of one number through the interface: Dial's rows
 *   with the number that holds the digits, a contact's second number
 *   among them; a number's calls and the hidden ones; a number of no
 *   digit refused; the same after a restart.
 *
 ****************************************************************************/

static void test_contacts_part(void **state)
{
  FAR struct ctt_s *t = ctt_new();

  assert_int_equal(ctt_run(t, g_part), 0);
  assert_null(g_part[t->step]);
  assert_int_equal(ctt_run(t, g_part_again), 0);
  assert_null(g_part_again[t->step]);
  ctt_free(t);
}

/****************************************************************************
 * Name: test_contacts_may
 *
 * Description:
 *   RFC 0038's who may: the system UI, Phone and the developer's shell
 *   read and write; Messages reads only; other apps and unknown callers
 *   nothing.
 *
 ****************************************************************************/

static void test_contacts_may(void **state)
{
  assert_true(contacts_may("ui", false, false));
  assert_true(contacts_may("ui", false, true));
  assert_true(contacts_may("org.pnut.phone", false, false));
  assert_true(contacts_may("org.pnut.phone", false, true));
  assert_true(contacts_may("", true, true));
  assert_true(contacts_may(NULL, true, false));
  assert_true(contacts_may("org.pnut.messages", false, false));
  assert_false(contacts_may("org.pnut.messages", false, true));
  assert_false(contacts_may("org.example.notes", false, false));
  assert_false(contacts_may("telephony", false, false));
  assert_false(contacts_may("", false, false));
  assert_false(contacts_may(NULL, false, false));
}

/****************************************************************************
 * Name: test_contacts_who
 *
 * Description:
 *   Who may, through the interface, as Service states names each caller:
 *   Messages reads but is refused a write; another app is refused; the
 *   system UI writes, Phone reads, the developer's shell deletes; a
 *   caller Service states does not know is refused; MatchPart is a read
 *   as Match is.
 *
 ****************************************************************************/

static void test_contacts_who(void **state)
{
  FAR struct ctt_s *t = ctt_new();

  t->states = true;
  assert_int_equal(ctt_run(t, g_who), 0);
  assert_null(g_who[t->step]);
  ctt_free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_contacts_life),
    cmocka_unit_test(test_contacts_calls),
    cmocka_unit_test(test_contacts_part),
    cmocka_unit_test(test_contacts_may),
    cmocka_unit_test(test_contacts_who),
  };

  return cmocka_run_group_tests_name("contacts", tests, NULL, NULL);
}
