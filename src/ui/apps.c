/****************************************************************************
 * pnut-os/src/ui/apps.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system's native apps, as Menu and Home show them, in the owner's
 * canvas's order.  The names are marked for translation (text.h): Menu's
 * are read from the system UI's catalogue, loaded already, and must be
 * what each app's own catalogue gives its manifest's name, which the
 * system shows elsewhere (app_name()); test_ui_names checks that they are.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>

#include "apps.h"
#include "icons.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The native apps' ids (RFC 0037): their services' names */

#define UI_ID_MESSAGES  "org.pnut.messages"
#define UI_ID_PHONE     "org.pnut.phone"
#define UI_ID_CALENDAR  "org.pnut.calendar"
#define UI_ID_CLOCK     "org.pnut.clock"
#define UI_ID_NOTES     "org.pnut.notes"
#define UI_ID_FILES     "org.pnut.files"
#define UI_ID_REMINDERS "org.pnut.reminders"
#define UI_ID_CALCULATOR  "org.pnut.calculator"
#define UI_ID_NETRADIO  "org.pnut.netradio"
#define UI_ID_TWOFOLD   "org.pnut.twofold"
#define UI_ID_WEATHER   "org.pnut.weather"
#define UI_ID_CHESS     "org.pnut.chess"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct ui_app_s g_tools[] =
{
  { N_("Clock"),      UI_ICON_CLOCK,      NULL, false, UI_ID_CLOCK },
  { N_("Files"),      UI_ICON_FILES,      NULL, false, UI_ID_FILES },
  { N_("Calculator"), UI_ICON_CALCULATOR, NULL, false, UI_ID_CALCULATOR },
  { N_("Recorder"),   UI_ICON_RECORDER,   NULL, false },
};

static const struct ui_app_s g_games[] =
{
  { N_("Chess"),      UI_ICON_CHESS,      NULL, false, UI_ID_CHESS },
  { N_("Twofold"),    UI_ICON_TWOFOLD,    NULL, false, UI_ID_TWOFOLD },
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct ui_folder_s g_ui_tools =
{
  N_("Tools"), UI_ICON_FOLDER, g_tools, sizeof(g_tools) / sizeof(g_tools[0])
};

const struct ui_folder_s g_ui_games =
{
  N_("Games"), UI_ICON_FOLDER, g_games, sizeof(g_games) / sizeof(g_games[0])
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct ui_app_s g_menu[] =
{
  { N_("Messages"),   UI_ICON_MESSAGES,   NULL,   false, UI_ID_MESSAGES },
  { N_("Phone"),      UI_ICON_PHONE,      NULL,   false, UI_ID_PHONE,
    "dial" },
  { N_("Contacts"),   UI_ICON_CONTACTS,   NULL,   false, UI_ID_PHONE,
    "contacts" },
  { N_("Email"),      UI_ICON_EMAIL,      NULL,        false },
  { N_("Calendar"),   UI_ICON_CALENDAR,   NULL,   false, UI_ID_CALENDAR },
  { N_("Reminders"),  UI_ICON_REMINDERS,  NULL,   false, UI_ID_REMINDERS },
  { N_("Notes"),      UI_ICON_NOTES,      NULL,   false, UI_ID_NOTES },
  { N_("Maps"),       UI_ICON_MAPS,       NULL,        false },
  { N_("Weather"),    UI_ICON_WEATHER,    NULL,   false, UI_ID_WEATHER },
  { N_("Reader"),     UI_ICON_READER,     NULL,        false },
  { N_("Read later"), UI_ICON_READ_LATER, NULL,        false },
  { N_("Settings"),   UI_ICON_SETTINGS,   NULL,        true },
  { N_("Podcasts"),   UI_ICON_PODCASTS,   NULL,        false },
  { N_("Music"),      UI_ICON_MUSIC,      NULL,        false },
  { N_("Radio"),      UI_ICON_NETRADIO,   NULL,   false, UI_ID_NETRADIO },
  { N_("AI chat"),    UI_ICON_AI_CHAT,    NULL,        false },
  { N_("Passwords"),  UI_ICON_PASSWORDS,  NULL,        false },
  { N_("Wallet"),     UI_ICON_WALLET,     NULL,        false },
  { N_("Tools"),      UI_ICON_FOLDER,     &g_ui_tools, false },
  { N_("Games"),      UI_ICON_FOLDER,     &g_ui_games, false },
};

static const struct ui_app_s g_shortcuts[] =
{
  { N_("Messages"),   UI_ICON_MESSAGES,   NULL,   false, UI_ID_MESSAGES },
  { N_("Phone"),      UI_ICON_PHONE,      NULL,   false, UI_ID_PHONE,
    "dial" },
  { N_("Calendar"),   UI_ICON_CALENDAR,   NULL,   false, UI_ID_CALENDAR },
  { N_("Reminders"),  UI_ICON_REMINDERS,  NULL,   false, UI_ID_REMINDERS },
  { N_("Reader"),     UI_ICON_READER,     NULL,        false },
  { N_("Maps"),       UI_ICON_MAPS,       NULL,        false },
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct ui_folder_s g_ui_menu =
{
  N_("Menu"), UI_ICON_MENU, g_menu, sizeof(g_menu) / sizeof(g_menu[0])
};

const struct ui_folder_s g_ui_shortcuts =
{
  N_("Home"), NULL, g_shortcuts, sizeof(g_shortcuts) / sizeof(g_shortcuts[0])
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/
