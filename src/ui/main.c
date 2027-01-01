/****************************************************************************
 * pnut-os/src/ui/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The ui program (RFC 0007): the system UI (RFC 0019) and Input
 * (RFC 0027).  NxInit starts it once the system program is ready.
 * Services know it by its name, "ui", and let it do what the owner may.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <libintl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "fb.h"
#include "input.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board's service, in the system program: the screen, the input devices */

#define UI_BOARD  "board"

/* Apps (RFC 0037): their manifests, and Service states' service, which
 * names them
 */

#define UI_APPS      "/etc/apps"

/* ... and their own files, a folder for each by its id (RFC 0010) */

#define UI_FILES     "/usr/lib/apps"

/* The font pack chosen in Settings › Font (RFC 0010: the program's own) */

#define UI_FONT      "/var/lib/ui/font"
#define UI_SERVICES  "services"

/* Time's alarms (the system program's), whose topic rings the ringing
 * screen
 */

#define UI_ALARMS    "alarms"

/* Telephony's service (its program's), whose call topic raises the call
 * screen
 */

#define UI_CALLS     "telephony"

/* A handler's budget: drawing a screen on the loop takes tens of ms on
 * the ESP32-S3 (25-60 ms measured), building one as long; over this the
 * library logs it
 */

#define UI_BUDGET_MS  250

/* Timers at once: the UI's own, its clients' and services', and up to
 * four for each of the apps' HOST_APPS slots (its Busy, a deadline, an
 * answer owed, events waiting); the call screen's 11 (its Telephony,
 * Contacts, Audio and Haptics clients', its Settings watch's client and
 * retry, the name's wait, the minute's tick and the ring's, both
 * periodic, Call ended's, Telephony's first reach), the permission
 * sheets' one (perm.c), the shake's 4 (scr_shake.c: its Motion and Haptics
 * clients', Motion's answer awaited, its screen's being seen or ten seconds
 * without movement, Motion asked again) and one to spare; from the heap
 */

#define UI_TIMERS     65

/* Descriptors, 31 beside the apps' connections: the log levels' Settings
 * link (2), the input devices (4: Board's three and the shell's virtual
 * keyboard), the header's topics (4), Notifications' client and topic
 * (RFC 0020), Time's alarm topic and its Alarms client (the ringing
 * screen's), the call topic and the call screen's Telephony, Contacts,
 * Audio and Haptics clients and its Settings watch of the call volume (7),
 * Service states' client and services topic, the apps' service's socket,
 * the screens' clients (Wi-Fi, Power, Telephony: 3, kept once opened),
 * one screen's Settings watch (2: Wi-Fi's, Mobile network's or Focus's,
 * never two of them on the stack), and the shake's Motion and Haptics
 * clients (2, while the phone is shaken).  Then the connections the apps'
 * service takes (served with conns 0: CONFIG_PNUT_LIB_CONNS, 8 by default,
 * 41 in all),
 * and 2 to spare: a descriptor closed in a handler frees its slot once
 * the batch of events is done (Board's client as the input devices open,
 * an app's connection gone as another comes).  Past that a watch fails
 * (-EBUSY): an app's connection is closed as it is accepted, logging
 * nothing, and the app tries again later.
 */

#define UI_FDS        (31 + CONFIG_PNUT_LIB_CONNS + 2)

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct input_s *input;
  FAR struct ui_s *ui;
  int ret;

  pnut_loop_defaults(&config);
  config.name    = "ui";
  config.levels  = true;
  config.workers = 0;
  config.jobs    = 0;
  config.budget  = UI_BUDGET_MS;
  config.timers  = UI_TIMERS;
  config.fds     = UI_FDS;

  /* The program's state is large (the apps' requests among it): from the
   * heap, in external memory, not in the internal memory statics take
   */

  ui    = calloc(1, sizeof(*ui));
  input = calloc(1, sizeof(*input));
  if (ui == NULL || input == NULL)
    {
      fprintf(stderr, "pnut_ui: no memory\n");
      free(ui);
      free(input);
      return EXIT_FAILURE;
    }

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  textdomain(UI_DOMAIN);          /* Its catalogues' (RFC 0017) */
#endif

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_ui: no loop: %d\n", ret);
      free(ui);
      free(input);
      return EXIT_FAILURE;
    }

  memset(&iconfig, 0, sizeof(iconfig));
  iconfig.display = &ui->display;
  input_init(input, &iconfig);

  memset(&uconfig, 0, sizeof(uconfig));
  uconfig.board       = UI_BOARD;
  uconfig.input       = input;
  uconfig.open_screen = fb_open;
  uconfig.open_input  = input_dev_open;
#ifdef CONFIG_PNUT_UI_KEYS_DEVICE
  uconfig.injected    = CONFIG_PNUT_UI_KEYS_DEVICE;
#endif
#ifdef CONFIG_PNUT_UI_SHAKE
  uconfig.shake       = true;
#endif
  uconfig.apps        = UI_APPS;
  uconfig.files       = UI_FILES;
  uconfig.font        = UI_FONT;
  uconfig.perms       = PERM_FILE;
  uconfig.notifications = "notifications";
  uconfig.alarms      = UI_ALARMS;
  uconfig.calls       = UI_CALLS;
  uconfig.services    = UI_SERVICES;
  ui_init(ui, &uconfig);

  /* The UI first: it starts LVGL, which Input's devices belong to */

  ret = pnut_module_add(loop, &ui->module);
  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &input->module);
    }

  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  free(input);
  free(ui);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
