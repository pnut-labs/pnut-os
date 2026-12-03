/****************************************************************************
 * pnut-os/tests/unit/test_ui_notes.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Notes app's screens as the system UI draws them: each built by the
 * app's own code (notesapp_build_*) from made-up notes, sent by a fake
 * app, drawn, and kept as tests/screens/notes-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "notesapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTES  "org.pnut.notes"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
};

/* The app's state its screens are built from, made up for each test */

static FAR struct notesapp_s *g_d;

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

static void note(FAR const char *title, FAR const char *preview,
                 bool pinned, int64_t ago)
{
  FAR struct notes_entry_s *e = &g_d->store.entries[g_d->store.count++];

  snprintf(e->name, sizeof(e->name), "%s.md", title);
  strlcpy(e->title, title, sizeof(e->title));
  strlcpy(e->preview, preview, sizeof(e->preview));
  e->pinned   = pinned;
  e->modified = FAKE_NOW - ago;
  e->size     = 200;
}

/* N1's notes: two pinned, then the others, the newest first */

static void four(void)
{
  note("Packing list", "For Sat\xe2\x80\x93Sun at Base camp.", true,
       27 * 60);
  note("Door and gate codes", "Ask Ada Example for the new ones", true,
       86400 + 3600);
  note("Q3 figures, for Tomek", "Revenue up on the mesh", false,
       122 * 60);
  note("Book ideas", "A lighthouse keeper who", false, 2 * 86400);
  g_d->listed = true;
  g_d->gen = 1;
}

/* The steps */

static void show_list(void)
{
  four();
  notesapp_build_list(g_d);
  send();
}

static void show_empty(void)
{
  g_d->listed = true;
  notesapp_build_list(g_d);
  send();
}

static void show_new(void)
{
  notesapp_build_note(g_d);
  send();
}

static void ask_delete(void)
{
  notesapp_build_confirm(g_d, NOTESAPP_OPT_DELETE, "Delete Packing list?",
                         "The note is removed from this phone. This "
                         "can\xe2\x80\x99t be undone.", "Delete");
  send();
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void img_list(void)
{
  save("notes-list");
}

static void img_options(void)
{
  save("notes-options");
}

static void img_delete(void)
{
  save("notes-delete");
}

static void img_empty(void)
{
  save("notes-empty");
}

static void img_new(void)
{
  save("notes-new");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, NOTES);
  g_manifest_name = "Notes";
  write_manifest(NOTES, "notes", 3, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  notesapp_init(g_d, NULL);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_notes_list
 *
 * Description:
 *   Notes (N1, choice 3A): the pinned ones first with the pin, then the
 *   newest; Options (N7); Delete asks first.
 ****************************************************************************/

static void test_notes_list(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 900, img_list },
    { 950, options },
    { 1900, img_options },
    { 1950, options },
    { 2000, ask_delete },
    { 2900, img_delete },
    { 2950, NULL },
  };

  run(steps, 10);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_notes_empty
 *
 * Description:
 *   No notes: Empty, its middle New; a new note, until the Editor (N4).
 ****************************************************************************/

static void test_notes_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_empty },
    { 900, img_empty },
    { 950, show_new },
    { 1900, img_new },
    { 1950, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_notes_list, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_empty, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_notes", tests, NULL, NULL);
}
