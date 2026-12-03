/****************************************************************************
 * pnut-os/tests/unit/test_ui_notes.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Notes app's screens as the system UI draws them: each built by the
 * app's own code (notesapp_build_*) from made-up notes, sent by a fake
 * app (an Editor's text written down after its Show, as the app's
 * edtext.c does), drawn, and kept as tests/screens/notes-*.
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

/* The note Note-Read and Note-Edit draw, as its file holds it */

#define PACKING \
  "# Packing list\n" \
  "\n" \
  "For Sat\xe2\x80\x93Sun at Base camp. Pack the night before, the bus " \
  "leaves at **06:40**.\n" \
  "\n" \
  "- [x] Sleeping bag\n" \
  "- [x] Stove and gas\n" \
  "- [ ] Head torch\n" \
  "- [ ] 2-person tent, poles\n" \
  "- [ ] Power bank for the LoRa node"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR
};

/* The app's state its screens are built from, made up for each test; its
 * Editor's text written down
 */

static FAR struct notesapp_s *g_d;
static struct edtext_s g_ed;
static int g_written;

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

static void written(FAR struct edtext_s *ed, int status)
{
  g_written = status;
}

/* The Editor's Show, then its text (the note as opened, or typed) */

static void send_text(FAR const char *text)
{
  edtext_init(&g_ed, &g_app.client, NULL, 0, written, NULL, NULL);
  assert_int_equal(edtext_show(&g_ed, &g_d->show, text, strlen(text)), 0);
}

/* Packing list opened, as the store read it */

static void opened(void)
{
  strcpy(g_d->open, "Packing list.md");
  strcpy(g_d->open_title, "Packing list");
  strcpy(g_d->orig, PACKING);
  g_d->orig_len = strlen(PACKING);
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
  send_text("");
}

static void show_reading(void)
{
  opened();
  notesapp_build_reading(g_d);
  send_text(g_d->orig);
}

/* Edit: typing at the end of "Head torch" (Note-Edit's cursor) */

static void show_editing(void)
{
  FAR const char *at = strstr(PACKING, "Head torch") + 10;

  opened();
  g_d->has_cursor = true;
  g_d->cursor = at - PACKING;
  notesapp_build_note(g_d);
  send_text(g_d->orig);
}

static void ask_discard(void)
{
  notesapp_build_confirm(g_d, NOTESAPP_OPT_DISCARD,
                         "Discard your changes?",
                         "The note goes back to how it was when you "
                         "opened it.", "Discard");
  send();
}

/* A save refused: why, under the text */

static void not_saved(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = NOTESAPP_NOTE;
  in.which_change = PNUT_UI_UPDATE_REQUEST_LINE_TAG;
  strcpy(in.change.line, "Not saved: no room");
  app_send_update(&g_app, &in);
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

static void img_reading(void)
{
  save("notes-reading");
}

static void img_editing(void)
{
  save("notes-editing");
}

static void img_discard(void)
{
  save("notes-discard");
}

static void img_not_saved(void)
{
  save("notes-not-saved");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, NOTES);
  g_manifest_name = "Notes";
  write_manifest(NOTES, "notes", 4, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  notesapp_init(g_d, NULL);
  g_written = -1;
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
 *   No notes: Empty, its middle New; a new note in the Editor (N4):
 *   "New note", its placeholder, Done off.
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
  assert_int_equal(g_written, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_notes_note
 *
 * Description:
 *   A note read (N3, choice 1B): its raw text in pages, middle Edit; Edit
 *   types it (N4) where the cursor was; Cancel, typed into, asks first; a
 *   save refused says why under the text.
 ****************************************************************************/

static void test_notes_note(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_reading },
    { 900, img_reading },
    { 950, show_editing },
    { 1900, img_editing },
    { 1950, not_saved },
    { 2900, img_not_saved },
    { 2950, ask_discard },
    { 3900, img_discard },
    { 3950, NULL },
  };

  run(steps, 11);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_written, PNUT_STATUS_OK);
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
    cmocka_unit_test_setup_teardown(test_notes_note, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_notes", tests, NULL, NULL);
}
