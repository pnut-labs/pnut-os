/****************************************************************************
 * pnut-os/tests/unit/test_ui_boot.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The boot screen's picture (src/boot), drawn here in the system UI's
 * fonts and theme, and written to build/unit/screens/boot.pbm, which
 * tools/screens.py compares with tests/screens/boot.png.  That image is
 * the picture: tools/stage-etc.sh makes the device's /etc/pnut/boot.pbm
 * from it, so a change of a font or of this drawing fails the screens'
 * check until it is looked at and kept (make screens).
 *
 * White; "pnut" in the largest bold font, the Sleep screen's clock's
 * (IBM Plex Mono Bold, 58 px), centred, a little above the middle; under
 * it three bullets in the plain font.  No other text: the boot screen shows
 * before Settings is read, so before the language is known.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <lvgl/lvgl.h>

#include "boot.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH    240
#define HEIGHT   320
#define PALETTE  8                      /* I1 buffers start with it */
#define STRIDE   (WIDTH / 8)

/* The word's middle this far above the screen's; the dots right under
 * the word's line
 */

#define BOOT_RAISE  24

/* Three bullets, U+2022, a space between them: 3 by 3 pixels each in the
 * plain font, where middle dots were 1 by 2
 */

#define BOOT_DOTS   "\xe2\x80\xa2 \xe2\x80\xa2 \xe2\x80\xa2"

#ifndef SCREENS_DIR
#  define SCREENS_DIR  "screens"
#endif

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* The word's font: Plex Mono Bold at 58 px with the text's letters, made
 * for this test alone (UI_BOOT_FONTS in the top-level Makefile)
 */

extern const lv_font_t g_ui_mono_bold_58_text;

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_buf[PALETTE + STRIDE * HEIGHT];
static uint8_t g_frame[STRIDE * HEIGHT];
static uint8_t g_drawn[STRIDE * HEIGHT];  /* By the boot program */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* An area's rows into the frame, as the system UI's display does */

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
  int32_t w = lv_area_get_width(area);
  uint32_t stride = lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_I1);
  int32_t y;

  for (y = area->y1; y <= area->y2; y++)
    {
      memcpy(g_frame + y * STRIDE + area->x1 / 8,
             px + PALETTE + (y - area->y1) * stride, (w + 7) / 8);
    }

  lv_display_flush_ready(disp);
}

/* The frame as a PBM picture (P4: a set bit black, the panel's white) */

static void save(FAR const char *path)
{
  FILE *f;
  size_t i;

  f = fopen(path, "wb");
  assert_non_null(f);
  fprintf(f, "P4\n%d %d\n", WIDTH, HEIGHT);
  for (i = 0; i < sizeof(g_frame); i++)
    {
      fputc((uint8_t)~g_frame[i], f);
    }

  fclose(f);
}

static void test_boot_picture(void **state)
{
  struct boot_picture_s pic;
  FAR uint8_t *data = NULL;
  lv_display_t *disp;
  lv_obj_t *scr;
  lv_obj_t *word;
  lv_obj_t *dots;
  ssize_t len;

  lv_init();
  theme_init();
  disp = lv_display_create(WIDTH, HEIGHT);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_I1);
  lv_display_set_buffers(disp, g_buf, NULL, sizeof(g_buf),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp, flush);

  scr = lv_screen_active();
  theme_screen(scr);

  word = lv_label_create(scr);
  theme_label(word, &g_ui_mono_bold_58_text);
  lv_label_set_text(word, "pnut");
  lv_obj_align(word, LV_ALIGN_CENTER, 0, -BOOT_RAISE);

  dots = lv_label_create(scr);
  theme_label(dots, &g_ui_sans_14);
  lv_label_set_text(dots, BOOT_DOTS);
  lv_obj_align_to(dots, word, LV_ALIGN_OUT_BOTTOM_MID, 0, 0);

  memset(g_frame, 0x00, sizeof(g_frame));
  lv_refr_now(disp);

  mkdir(SCREENS_DIR, 0755);
  save(SCREENS_DIR "/boot.pbm");

  /* The boot program draws that picture as it is here */

  len = boot_load(SCREENS_DIR "/boot.pbm", BOOT_HEADER_MAX +
                  sizeof(g_frame), &data);
  assert_int_equal(len, strlen("P4\n240 320\n") + sizeof(g_frame));
  assert_int_equal(boot_parse(data, len, &pic), 0);
  memset(g_drawn, 0x5a, sizeof(g_drawn));
  assert_int_equal(boot_draw(&pic, g_drawn, STRIDE, WIDTH, HEIGHT), 0);
  assert_memory_equal(g_drawn, g_frame, sizeof(g_frame));
  free(data);

  lv_deinit();
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_boot_picture),
  };

  return cmocka_run_group_tests_name("ui_boot", tests, NULL, NULL);
}
