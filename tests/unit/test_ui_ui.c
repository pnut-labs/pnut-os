/****************************************************************************
 * pnut-os/tests/unit/test_ui_ui.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The ui module (ui.c): ready as it starts, whether Board answers or not
 * (a program that is never ready keeps a firmware update on trial from
 * being confirmed, RFC 0013), and the screen shown once there is one.
 * The input devices Board's description names are opened, and the shell's
 * virtual keyboard beside them, when the image has one.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "input.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH   240
#define HEIGHT  320
#define STRIDE  (WIDTH / 8)

/* The virtual keyboard's path the test gives the UI (made up) */

#define UKBD    "/dev/test-ukbd"
#define OPENS   8

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_frame[STRIDE * HEIGHT];
static struct ui_s g_ui;
static struct input_s g_input;
static int g_updates;
static int g_fulls;
static bool g_ready;
static bool g_shown;              /* The screen open, when checked */

/* Board's fake, and the devices the UI asked to open: their paths and
 * kinds; the virtual keyboard's open fails when g_no_ukbd
 */

static struct pnut_module_s g_owners;
static struct pnut_board_server_s g_board;
static char g_paths[OPENS][32];
static enum input_dev_kind_e g_kinds[OPENS];
static int g_opens;
static bool g_no_ukbd;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int fake_update(FAR void *arg, int16_t x, int16_t y, int16_t w,
                       int16_t h, bool full)
{
  g_updates++;
  g_fulls += full;
  return 0;
}

static const struct display_ops_s g_ops =
{
  fake_update
};

static void check(FAR struct pnut_loop_s *loop,
                  FAR struct pnut_timer_s *timer, FAR void *arg)
{
  g_ready = pnut_loop_ready(loop);
  g_shown = g_ui.shown;
  pnut_loop_stop(loop, 0);
}

/* The device's hooks, faked: a screen in memory (the UI unmaps it and
 * closes its descriptor as it stops), the input devices recorded
 */

static int fake_open_screen(FAR const char *path,
                            FAR struct display_config_s *config,
                            FAR size_t *len)
{
  FAR void *map;

  map = mmap(NULL, sizeof(g_frame), PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  assert_true(map != MAP_FAILED);
  memset(map, 0xff, sizeof(g_frame));
  config->frame  = map;
  config->stride = STRIDE;
  config->width  = WIDTH;
  config->height = HEIGHT;
  config->ops    = &g_ops;
  *len = sizeof(g_frame);
  return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

static int fake_open_input(FAR struct input_s *in, FAR const char *path,
                           enum input_dev_kind_e kind)
{
  assert_true(g_opens < OPENS);
  strlcpy(g_paths[g_opens], path, sizeof(g_paths[0]));
  g_kinds[g_opens++] = kind;
  return g_no_ukbd && kind == INPUT_DEV_INJECTED ? -ENOENT : 0;
}

/* Board's description: the T-Deck Max's screen and input devices */

static void fake_part(FAR pnut_board_description_t *d,
                      pnut_board_part_kind_t kind, FAR const char *device)
{
  FAR pnut_board_part_t *part = &d->parts[d->parts_count++];

  part->kind = kind;
  strlcpy(part->device, device, sizeof(part->device));
}

static void fake_describe(FAR struct pnut_board_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_board_describe_request_t *in,
                          FAR void *arg)
{
  FAR pnut_board_description_t *d = calloc(1, sizeof(*d));

  assert_non_null(d);
  fake_part(d, PNUT_BOARD_PART_KIND_SCREEN, "/dev/fb0");
  fake_part(d, PNUT_BOARD_PART_KIND_KEYBOARD, "/dev/kbd0");
  fake_part(d, PNUT_BOARD_PART_KIND_FUNCTION_KEYS, "/dev/softkeys");
  fake_part(d, PNUT_BOARD_PART_KIND_TOUCH, "/dev/input0");
  pnut_board_describe_reply(server, req, PNUT_STATUS_OK, d);
  free(d);
}

static const struct pnut_board_handlers_s g_board_handlers =
{
  fake_describe
};

static int owners_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  return pnut_board_serve(loop, "board", 0, &g_board_handlers, NULL,
                          &g_board);
}

static void owners_stop(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  pnut_board_close(&g_board);
}

/* The UI with a Board's service of that name, or none (the screen given);
 * with "board", Board's fake answers, and the device's hooks are the
 * fakes, the virtual keyboard's path injected
 */

static void run_with(FAR const char *board,
                     FAR const struct display_config_s *screen,
                     FAR const char *injected)
{
  struct pnut_loop_config_s lconfig;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  FAR struct pnut_loop_s *loop;
  char dir[] = "/tmp/pnut-ui-XXXXXX";
  bool fake = board != NULL && strcmp(board, "board") == 0;

  assert_non_null(mkdtemp(dir));
  pnut_loop_defaults(&lconfig);
  lconfig.rundir = dir;
  assert_int_equal(pnut_loop_create(&lconfig, &loop), 0);

  if (fake)
    {
      memset(&g_owners, 0, sizeof(g_owners));
      g_owners.name  = "owners";
      g_owners.start = owners_start;
      g_owners.stop  = owners_stop;
      assert_int_equal(pnut_module_add(loop, &g_owners), 0);
    }

  memset(&iconfig, 0, sizeof(iconfig));
  iconfig.display = &g_ui.display;
  input_init(&g_input, &iconfig);

  memset(&uconfig, 0, sizeof(uconfig));
  uconfig.board  = board;
  uconfig.screen = screen;
  uconfig.input  = &g_input;
  if (fake)
    {
      uconfig.open_screen = fake_open_screen;
      uconfig.open_input  = fake_open_input;
      uconfig.injected    = injected;
    }

  g_opens = 0;
  ui_init(&g_ui, &uconfig);

  assert_int_equal(pnut_module_add(loop, &g_ui.module), 0);
  assert_int_equal(pnut_module_add(loop, &g_input.module), 0);

  g_updates = 0;
  g_fulls   = 0;
  g_ready   = false;
  assert_int_equal(pnut_timer_start(loop, 300, 0, check, NULL, NULL), 0);
  assert_int_equal(pnut_loop_run(loop), 0);
  pnut_loop_destroy(loop);
  rmdir(dir);
}

static void run(FAR const char *board,
                FAR const struct display_config_s *screen)
{
  run_with(board, screen, NULL);
}

static void test_ui_screen(void **state)
{
  struct display_config_s screen;

  memset(g_frame, 0xff, sizeof(g_frame));
  memset(&screen, 0, sizeof(screen));
  screen.frame  = g_frame;
  screen.stride = STRIDE;
  screen.width  = WIDTH;
  screen.height = HEIGHT;
  screen.ops    = &g_ops;

  run(NULL, &screen);
  assert_true(g_ready);
  assert_int_equal(g_updates, 1);

  /* Home, the first draw, a full refresh: the boot screen's picture is
   * on the glass, whose ghost a partial one would leave
   */

  assert_int_equal(g_fulls, 1);
}

static void test_ui_no_board(void **state)
{
  /* No Board's service: ready all the same, no screen */

  run("nosuchboard", NULL);
  assert_true(g_ready);
  assert_false(g_ui.shown);
  assert_int_equal(g_updates, 0);
}

/* test_input_injected_device_opened: Board's keyboard, function keys and
 * touch screen opened, then the shell's virtual keyboard as one of its
 * own kind (Input marks its keys); an image without one (no path, or the
 * device missing) starts all the same, its three devices opened
 */

static void test_input_injected_device_opened(void **state)
{
  run_with("board", NULL, UKBD);
  assert_true(g_ready);
  assert_true(g_shown);
  assert_int_equal(g_opens, 4);
  assert_string_equal(g_paths[0], "/dev/kbd0");
  assert_int_equal(g_kinds[0], INPUT_DEV_KEYS);
  assert_string_equal(g_paths[1], "/dev/softkeys");
  assert_int_equal(g_kinds[1], INPUT_DEV_KEYS);
  assert_string_equal(g_paths[2], "/dev/input0");
  assert_int_equal(g_kinds[2], INPUT_DEV_TOUCH);
  assert_string_equal(g_paths[3], UKBD);
  assert_int_equal(g_kinds[3], INPUT_DEV_INJECTED);

  run_with("board", NULL, NULL);
  assert_true(g_ready);
  assert_true(g_shown);
  assert_int_equal(g_opens, 3);
  assert_int_not_equal(g_kinds[0], INPUT_DEV_INJECTED);
  assert_int_not_equal(g_kinds[1], INPUT_DEV_INJECTED);
  assert_int_not_equal(g_kinds[2], INPUT_DEV_INJECTED);

  g_no_ukbd = true;
  run_with("board", NULL, UKBD);
  g_no_ukbd = false;
  assert_true(g_ready);
  assert_true(g_shown);
  assert_int_equal(g_opens, 4);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_ui_screen),
    cmocka_unit_test(test_ui_no_board),
    cmocka_unit_test(test_input_injected_device_opened),
  };

  return cmocka_run_group_tests_name("ui_ui", tests, NULL, NULL);
}
