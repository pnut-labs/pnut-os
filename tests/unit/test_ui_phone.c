/****************************************************************************
 * pnut-os/tests/unit/test_ui_phone.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Phone and Contacts app's screens as the system UI draws them: each
 * built by the app's own code (phoneapp_build_*) from made-up contacts and
 * calls, sent by a fake app, drawn, and kept as tests/screens/phone-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PHONE  "org.pnut.phone"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE
};

/* The app's state its screens are built from, made up for each test */

static FAR struct phoneapp_s *g_d;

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

static void send(void)
{
  app_send_show(&g_app, &g_d->show);
}

static void row(uint32_t id, bool fav, FAR const char *name,
                FAR const char *number)
{
  FAR struct phoneapp_row_s *r = &g_d->rows[g_d->nrows++];

  r->id = id;
  r->favourite = fav;
  strcpy(r->name, name);
  strcpy(r->number, number);
}

/* Mama (PH4): two numbers, the home one called, an address, a LoRa node,
 * her names and Show as
 */

static void mama(FAR pnut_contacts_contact_t *c)
{
  memset(c, 0, sizeof(*c));
  c->id = 2;
  strcpy(c->first, "Ewa");
  strcpy(c->last, "Example");
  strcpy(c->show_as, "Mama");
  strcpy(c->numbers[0].number, "+1 000 555 0101");
  c->numbers[0].kind = PNUT_CONTACTS_NUMBER_KIND_MOBILE;
  strcpy(c->numbers[1].number, "+1 000 555 0102");
  c->numbers[1].kind = PNUT_CONTACTS_NUMBER_KIND_HOME;
  c->numbers_count = 2;
  strcpy(c->emails[0].address, "ewa@example.com");
  c->emails_count = 1;
  strcpy(c->nodes[0].id, "7F3A");
  c->nodes_count = 1;
  c->favourite = true;
  c->revision = 1000;
}

static void call(uint32_t id, FAR const char *number, uint32_t contact,
                 FAR const char *name, int dir, int result,
                 uint32_t seconds, int64_t ago)
{
  FAR pnut_contacts_call_t *c = &g_d->calls[g_d->ncalls++];

  memset(c, 0, sizeof(*c));
  c->id = id;
  strcpy(c->number, number);
  c->contact = contact;
  strcpy(c->name, name);
  c->direction = dir;
  c->result = result;
  c->seconds = seconds;
  c->began = FAKE_NOW - ago;
}

/* The steps */

static void show_list(void)
{
  row(2, true, "Mama", "+1 000 555 0102");
  row(5, true, "Ola Example", "+10005550105");
  row(1, false, "Ada Example", "+10005550100");
  row(3, false, "\xc5\x81ucja \xc5\xbb" "ak", "601 234 567");
  row(4, false, "Tomek Example", "+10005550104");
  row(6, false, "+10005550106", "+10005550106");
  row(7, false, "Base camp", "");
  phoneapp_build_list(g_d);
  send();
}

static void show_list_empty(void)
{
  phoneapp_build_list(g_d);
  send();
}

static void show_contact(void)
{
  mama(&g_d->contact);
  phoneapp_build_contact(g_d);
  send();
}

static void show_edit(void)
{
  mama(&g_d->edit);
  phoneapp_build_edit(g_d);
  send();
}

static void show_new(void)
{
  memset(&g_d->edit, 0, sizeof(g_d->edit));
  strcpy(g_d->edit.numbers[0].number, "+48221234567");
  g_d->edit.numbers_count = 1;
  phoneapp_build_edit(g_d);
  send();
}

static void show_recent(void)
{
  call(101, "+10005550101", 2, "Mama", PNUT_CONTACTS_CALL_DIRECTION_IN,
       PNUT_CONTACTS_CALL_RESULT_MISSED, 0, 86 * 60);
  call(102, "+10005550104", 4, "Tomek Example",
       PNUT_CONTACTS_CALL_DIRECTION_OUT,
       PNUT_CONTACTS_CALL_RESULT_ANSWERED, 250, 4 * 3600);
  call(103, "+48221234567", 0, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
       PNUT_CONTACTS_CALL_RESULT_ANSWERED, 70, 86400);
  call(104, "+10005550100", 1, "Ada Example",
       PNUT_CONTACTS_CALL_DIRECTION_OUT,
       PNUT_CONTACTS_CALL_RESULT_UNANSWERED, 0, 86400 + 3600);
  call(105, "", 0, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
       PNUT_CONTACTS_CALL_RESULT_MISSED, 0, 2 * 86400);
  call(106, "+10005550101", 2, "Mama", PNUT_CONTACTS_CALL_DIRECTION_IN,
       PNUT_CONTACTS_CALL_RESULT_ANSWERED, 25 * 60, 3 * 86400);
  phoneapp_build_recent(g_d);
  send();
}

static void show_recent_empty(void)
{
  phoneapp_build_recent(g_d);
  send();
}

static void show_number(void)
{
  strcpy(g_d->number, "+48221234567");
  call(103, "+48221234567", 0, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
       PNUT_CONTACTS_CALL_RESULT_ANSWERED, 70, 86400);
  call(98, "+48221234567", 0, "", PNUT_CONTACTS_CALL_DIRECTION_OUT,
       PNUT_CONTACTS_CALL_RESULT_UNANSWERED, 0, 5 * 86400);
  call(90, "+48221234567", 0, "", PNUT_CONTACTS_CALL_DIRECTION_IN,
       PNUT_CONTACTS_CALL_RESULT_MISSED, 0, 9 * 86400);
  memcpy(g_d->number_calls, g_d->calls, 3 * sizeof(g_d->calls[0]));
  g_d->nnumber_calls = 3;
  assert_int_equal(pnut_tz_parse(FAKE_RULE, &g_d->tz), 0);
  phoneapp_build_number(g_d, FAKE_NOW);
  send();
}

/* Dial (PH1): a number being typed, the contacts that hold it */

static void match(uint32_t id, FAR const char *name, FAR const char *number)
{
  FAR struct phoneapp_row_s *m = &g_d->matches[g_d->nmatches++];

  m->id = id;
  strcpy(m->name, name);
  strcpy(m->number, number);
}

static void show_dial(void)
{
  g_d->view = PHONEAPP_VIEW_DIAL;
  strcpy(g_d->dial, "6012345");
  match(3, "\xc5\x81ucja \xc5\xbb" "ak", "601 234 567");
  match(8, "Piotr Example", "+48601234590");
  phoneapp_build_dial(g_d);
  send();
}

static void show_dial_empty(void)
{
  g_d->view = PHONEAPP_VIEW_DIAL;
  phoneapp_build_dial(g_d);
  send();
}

/* Dial when no call can be made: the SIM asks for its PIN */

static void show_dial_cant(void)
{
  g_d->view = PHONEAPP_VIEW_DIAL;
  g_d->info_known = true;
  g_d->tel_info.modem = PNUT_TELEPHONY_INFO_MODEM_ON;
  g_d->tel_info.sim = PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN;
  strcpy(g_d->dial, "6012345");
  phoneapp_build_dial(g_d);
  send();
}

/* 112 typed (choice 2B): Enter held calls it, the hint says so */

static void show_dial_112(void)
{
  g_d->view = PHONEAPP_VIEW_DIAL;
  g_d->tel_info.sim = PNUT_TELEPHONY_INFO_SIM_READY;
  g_d->tel_info.registration = PNUT_TELEPHONY_INFO_REGISTRATION_HOME;
  strcpy(g_d->dial, "112");
  phoneapp_build_dial(g_d);
  assert_int_equal(g_d->show.content.readout.hold_count, 1);
  assert_int_equal(g_d->show.content.readout.hold[0], PHONEAPP_ROW_CALL);
  assert_string_equal(g_d->show.content.readout.hint,
                      "Hold Enter to call.");
  send();
}

/* 112 typed with no network: the call may fail (Phone-Spec, emergency
 * 07); then its call not placed, another call still under way
 */

static void show_dial_112_cant(void)
{
  g_d->view = PHONEAPP_VIEW_DIAL;
  g_d->info_known = true;
  g_d->tel_info.modem = PNUT_TELEPHONY_INFO_MODEM_ON;
  g_d->tel_info.sim = PNUT_TELEPHONY_INFO_SIM_READY;
  g_d->tel_info.registration =
    PNUT_TELEPHONY_INFO_REGISTRATION_SEARCHING;
  strcpy(g_d->dial, "112");
  phoneapp_build_dial(g_d);
  send();
}

/* 112 typed with no SIM: the modem off, as Telephony leaves it, which
 * places no call then, not even this one
 */

static void show_dial_112_off(void)
{
  g_d->view = PHONEAPP_VIEW_DIAL;
  g_d->info_known = true;
  g_d->tel_info.modem = PNUT_TELEPHONY_INFO_MODEM_OFF;
  g_d->tel_info.reason = PNUT_TELEPHONY_INFO_REASON_NO_SIM;
  strcpy(g_d->dial, "112");
  phoneapp_build_dial(g_d);
  send();
}

static void show_dial_refused(void)
{
  g_d->tel_info.registration = PNUT_TELEPHONY_INFO_REGISTRATION_HOME;
  g_d->refused = PHONEAPP_REFUSED_IN_CALL;
  phoneapp_build_dial(g_d);
  send();
}

static void tap_title(void)
{
  tap(60, 3 + 13 + 13);
}

/* Sheets over a screen, as the app sends them */

static void ask_delete(void)
{
  phoneapp_build_confirm(g_d, PHONEAPP_OPT_DELETE, 2, "Delete Mama?",
                         "Numbers and addresses go from this phone. Calls "
                         "stay in Recent.", "Delete");
  send();
}

static void ask_discard(void)
{
  phoneapp_build_confirm(g_d, PHONEAPP_OPT_DISCARD, 0,
                         "Discard your changes?", "", "Discard");
  send();
}

static void ask_kind(void)
{
  mama(&g_d->edit);
  phoneapp_build_kind(g_d, 0);
  send();
}

static void ask_clear(void)
{
  phoneapp_build_confirm(g_d, PHONEAPP_OPT_CLEAR, 0, "Clear all calls?",
                         "Recent is emptied on this phone. Contacts stay.",
                         "Clear");
  send();
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void down_to_page2(void)
{
  int i;

  for (i = 0; i < 8; i++)
    {
      key('s', false);
    }
}

static void img_list(void)
{
  save("phone-contacts");
}

static void img_list_empty(void)
{
  save("phone-contacts-empty");
}

static void img_contact(void)
{
  save("phone-contact");
}

static void img_contact_options(void)
{
  save("phone-contact-options");
}

static void img_delete(void)
{
  save("phone-delete");
}

static void img_edit(void)
{
  save("phone-edit");
}

static void img_edit2(void)
{
  save("phone-edit-2");
}

static void img_kind(void)
{
  save("phone-kind");
}

static void img_discard(void)
{
  save("phone-discard");
}

static void img_new(void)
{
  save("phone-new");
}

static void img_recent(void)
{
  save("phone-recent");
}

static void img_recent_options(void)
{
  save("phone-recent-options");
}

static void img_recent_empty(void)
{
  save("phone-recent-empty");
}

static void img_clear(void)
{
  save("phone-clear");
}

static void img_number(void)
{
  save("phone-number");
}

static void img_dial(void)
{
  save("phone-dial");
}

static void img_dial_empty(void)
{
  save("phone-dial-empty");
}

static void img_dial_cant(void)
{
  save("phone-dial-cant");
}

static void img_dial_views(void)
{
  save("phone-dial-views");
}

static void img_emergency(void)
{
  save("phone-emergency");
}

static void img_dial_112_cant(void)
{
  save("phone-dial-112-cant");
}

static void img_dial_refused(void)
{
  save("phone-dial-refused");
}

static void img_dial_112_off(void)
{
  save("phone-dial-112-off");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, PHONE);
  g_manifest_name = "Phone";
  write_manifest(PHONE, "phone", 7, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  phoneapp_init(g_d);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_phone_contacts
 *
 * Description:
 *   Contacts (PH3, choice 2B): favourites first, initials, the default
 *   number; none: Empty, its middle New.
 ****************************************************************************/

static void test_phone_contacts(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 900, img_list },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

static void test_phone_contacts_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list_empty },
    { 900, img_list_empty },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_phone_contact
 *
 * Description:
 *   A contact (PH4): its numbers, the default first, to call; its
 *   address, node and names; Options; Delete asks first.
 ****************************************************************************/

static void test_phone_contact(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_contact },
    { 900, img_contact },
    { 950, options },
    { 1900, img_contact_options },
    { 1950, options },
    { 2000, ask_delete },
    { 2900, img_delete },
    { 2950, NULL },
  };

  run(steps, 10);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_phone_edit
 *
 * Description:
 *   Edit contact (PH5) and its second page; Change kind's Choice;
 *   Discard's Confirm; New, from a number of Recent.
 ****************************************************************************/

static void test_phone_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_edit },
    { 900, img_edit },
    { 950, down_to_page2 },
    { 1900, img_edit2 },
    { 2000, ask_kind },
    { 2900, img_kind },
    { 3000, show_edit },
    { 3100, ask_discard },
    { 3900, img_discard },
    { 3950, NULL },
  };

  run(steps, 12);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

static void test_phone_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_new },
    { 900, img_new },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_phone_recent
 *
 * Description:
 *   Recent (PH2): a missed call bold, the unknown number grouped, a
 *   hidden one; Options; Clear all asks first; none: Empty.  A number not
 *   in contacts: its screen.
 ****************************************************************************/

static void test_phone_recent(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_recent },
    { 900, img_recent },
    { 950, options },
    { 1900, img_recent_options },
    { 1950, options },
    { 2000, ask_clear },
    { 2900, img_clear },
    { 2950, NULL },
  };

  run(steps, 10);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

static void test_phone_recent_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_recent_empty },
    { 900, img_recent_empty },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

static void test_phone_number(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_number },
    { 900, img_number },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_phone_dial
 *
 * Description:
 *   Dial (PH1): the number in threes, the Call row, the contacts that hold
 *   it; the view menu over it (Dial, Recent, Contacts); nothing typed: the
 *   hint alone.
 ****************************************************************************/

static void test_phone_dial(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial },
    { 900, img_dial },
    { 950, tap_title },
    { 1900, img_dial_views },
    { 1950, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

static void test_phone_dial_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial_empty },
    { 900, img_dial_empty },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_phone_dial_cant
 *
 * Description:
 *   Dial, can't call (phone.md's missing designs): the Call row says why,
 *   "SIM locked".  112: "Emergency number", the hint "Hold Enter to
 *   call." (choice 2B), no Confirm.
 ****************************************************************************/

static void test_phone_dial_cant(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial_cant },
    { 900, img_dial_cant },
    { 950, show_dial_112 },
    { 1900, img_emergency },
    { 1950, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_phone_dial_emergency
 *
 * Description:
 *   112's Call row (no board: Dial's can't-call pattern): with no network,
 *   "No network, the call may fail" (Phone-Spec, emergency 07); its call
 *   not placed, "Couldn't call" and why.
 ****************************************************************************/

static void test_phone_dial_emergency(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial_112_cant },
    { 900, img_dial_112_cant },
    { 950, show_dial_refused },
    { 1700, img_dial_refused },
    { 1750, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_d->show.content.readout.rows[0].detail,
                      "Couldn\xe2\x80\x99t call \xc2\xb7 In a call");
}

/****************************************************************************
 * Name: test_phone_dial_emergency_off
 *
 * Description:
 *   112's Call row with no SIM, the modem off (no board: Dial's can't-call
 *   pattern): Telephony places no call, so "No SIM · can't call",
 *   never that the call may fail.
 ****************************************************************************/

static void test_phone_dial_emergency_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial_112_off },
    { 900, img_dial_112_off },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_d->show.content.readout.rows[0].detail,
                      "No SIM \xc2\xb7 can\xe2\x80\x99t call");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_phone_contacts, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_contacts_empty, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phone_contact, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_edit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_recent, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_recent_empty, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phone_number, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_dial, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_dial_empty, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phone_dial_cant, setup, teardown),
    cmocka_unit_test_setup_teardown(test_phone_dial_emergency, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_phone_dial_emergency_off, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_phone", tests, NULL, NULL);
}
