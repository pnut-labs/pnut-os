/****************************************************************************
 * pnut-os/tests/unit/test_uc8253.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The T-Deck Max's e-paper driver, the nuttx fork's own
 * (nuttx/drivers/lcd/uc8253.c), built for the computer with the kernel's
 * few parts it needs faked (fake_nuttx) and its refresh thread left out,
 * so that a redraw refreshes before it returns.  Its SPI bus is a fake
 * panel that keeps what the controller is sent: its two frames, the
 * partial window, and each refresh with what the glass shows after it.
 * The tests start each from a reset, as the LCD framebuffer driver does:
 * its first flush with the panel off, then the panel on.
 *
 * The Makefile builds it only with the nuttx submodule checked out.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include "uc8253.c"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FRAME_SIZE  UC8253_FBSIZE

/* A small change, byte aligned: rows 10 to 19, pixels 16 to 31 */

#define SMALL_X     16
#define SMALL_Y     10
#define SMALL_W     16
#define SMALL_H     10

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct fake_panel_s
{
  bool cmd;                     /* The next byte is a command */
  uint8_t last;                 /* The last command */
  size_t args;                  /* Its data bytes so far */
  bool inwin;                   /* Between PTIN and PTOUT */
  uint8_t win[7];               /* The partial window, as PTL gives it */
  uint8_t ram[2][FRAME_SIZE];   /* DTM1 and DTM2 */
  uint8_t glass[FRAME_SIZE];    /* What the glass shows */
  uint8_t first[FRAME_SIZE];    /* The glass after the first good refresh */
  int refreshes;                /* Refreshes the panel was asked for */
  int partials;                 /* Of them, partial */
  char kinds[8];                /* Each: h hung, f full, p partial */
  int hang;                     /* Refreshes still to hang */
  bool shown;                   /* One has changed the glass */
  bool busy;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct fake_panel_s g_panel;
static FAR struct lcd_dev_s *g_dev;
static struct lcd_planeinfo_s g_plane;
static uint8_t g_picture[FRAME_SIZE];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The fake panel: the controller's side of the bus */

static void panel_command(uint8_t cmd)
{
  g_panel.last = cmd;
  g_panel.args = 0;
  g_panel.busy = false;

  switch (cmd)
    {
      case UC8253_PTIN:
        g_panel.inwin = true;
        break;

      case UC8253_PTOUT:
        g_panel.inwin = false;
        break;

      case UC8253_DRF:
        assert_true((size_t)g_panel.refreshes < sizeof(g_panel.kinds) - 1);
        if (g_panel.hang > 0)
          {
            /* It stays busy, and the glass does not change */

            g_panel.hang--;
            g_panel.busy = true;
            g_panel.kinds[g_panel.refreshes++] = 'h';
            break;
          }

        if (g_panel.inwin)
          {
            fb_coord_t x0 = g_panel.win[0] >> 3;
            fb_coord_t x1 = g_panel.win[1] >> 3;
            fb_coord_t y0 = (g_panel.win[2] << 8) | g_panel.win[3];
            fb_coord_t y1 = (g_panel.win[4] << 8) | g_panel.win[5];
            fb_coord_t row;

            for (row = y0; row <= y1; row++)
              {
                memcpy(g_panel.glass + row * UC8253_ROWSIZE + x0,
                       g_panel.ram[1] + row * UC8253_ROWSIZE + x0,
                       x1 - x0 + 1);
              }

            g_panel.partials++;
            g_panel.kinds[g_panel.refreshes++] = 'p';
          }
        else
          {
            memcpy(g_panel.glass, g_panel.ram[1], FRAME_SIZE);
            g_panel.kinds[g_panel.refreshes++] = 'f';
          }

        if (!g_panel.shown)
          {
            memcpy(g_panel.first, g_panel.glass, FRAME_SIZE);
            g_panel.shown = true;
          }
        break;

      default:
        break;
    }
}

static void panel_data(uint8_t byte)
{
  FAR uint8_t *ram;
  size_t offset;
  size_t wbytes;

  switch (g_panel.last)
    {
      case UC8253_PTL:
        if (g_panel.args < sizeof(g_panel.win))
          {
            g_panel.win[g_panel.args] = byte;
          }
        break;

      case UC8253_DTM1:
      case UC8253_DTM2:
        ram    = g_panel.ram[g_panel.last == UC8253_DTM1 ? 0 : 1];
        offset = g_panel.args;
        if (g_panel.inwin)
          {
            wbytes = ((g_panel.win[1] >> 3) - (g_panel.win[0] >> 3)) + 1;
            offset = (((g_panel.win[2] << 8) | g_panel.win[3]) +
                      g_panel.args / wbytes) * UC8253_ROWSIZE +
                     (g_panel.win[0] >> 3) + g_panel.args % wbytes;
          }

        assert_true(offset < FRAME_SIZE);
        ram[offset] = byte;
        break;

      default:
        break;
    }

  g_panel.args++;
}

/* The bus, as the driver sees it */

static int spi_lock(FAR struct spi_dev_s *dev, bool lock)
{
  return OK;
}

static void spi_select(FAR struct spi_dev_s *dev, uint32_t devid,
                       bool selected)
{
}

static uint32_t spi_setfrequency(FAR struct spi_dev_s *dev,
                                 uint32_t frequency)
{
  return frequency;
}

static int spi_cmddata(FAR struct spi_dev_s *dev, uint32_t devid, bool cmd)
{
  g_panel.cmd = cmd;
  return OK;
}

static uint32_t spi_send(FAR struct spi_dev_s *dev, uint32_t wd)
{
  if (g_panel.cmd)
    {
      panel_command((uint8_t)wd);
    }
  else
    {
      panel_data((uint8_t)wd);
    }

  return 0;
}

static void spi_exchange(FAR struct spi_dev_s *dev,
                         FAR const void *txbuffer, FAR void *rxbuffer,
                         size_t nwords)
{
  FAR const uint8_t *tx = txbuffer;
  size_t i;

  for (i = 0; i < nwords; i++)
    {
      spi_send(dev, tx[i]);
    }
}

static const struct spi_ops_s g_spiops =
{
  .lock         = spi_lock,
  .select       = spi_select,
  .setfrequency = spi_setfrequency,
  .cmddata      = spi_cmddata,
  .send         = spi_send,
  .exchange     = spi_exchange,
};

static struct spi_dev_s g_spi =
{
  .ops = &g_spiops,
};

/* The board's lines */

static void board_set_rst(bool on)
{
}

static bool board_check_busy(void)
{
  return g_panel.busy;
}

static const struct uc8253_priv_s g_board =
{
  .set_rst    = board_set_rst,
  .check_busy = board_check_busy,
};

/* A reset: the driver bound afresh, the LCD framebuffer driver's first
 * flush of its zeroed buffer with the panel still off, then the panel on.
 * The glass shows what it showed before.
 */

static void reset(void)
{
  uint8_t zero[UC8253_ROWSIZE];
  fb_coord_t row;

  free(g_uc8253.glass);
  memset(&g_uc8253, 0, sizeof(g_uc8253));
  memset(&g_panel, 0, sizeof(g_panel));
  memset(g_panel.glass, 0x55, FRAME_SIZE);

  g_dev = uc8253_initialize(&g_spi, &g_board);
  assert_non_null(g_dev);
  assert_int_equal(g_dev->getplaneinfo(g_dev, 0, &g_plane), OK);

  memset(zero, 0, sizeof(zero));
  for (row = 0; row < UC8253_YRES; row++)
    {
      assert_int_equal(g_plane.putrun(g_dev, row, 0, zero, UC8253_XRES),
                       OK);
    }

  assert_int_equal(g_plane.redraw(g_dev), OK);
  assert_int_equal(g_dev->setpower(g_dev, CONFIG_LCD_MAXPOWER), OK);
  assert_int_equal(g_panel.refreshes, 0);
}

/* The boot screen's picture, written whole into the frame: a pattern
 * neither white nor black
 */

static void draw_picture(void)
{
  size_t i;

  for (i = 0; i < FRAME_SIZE; i++)
    {
      g_picture[i] = (uint8_t)(0x0f << ((i / UC8253_ROWSIZE) & 4));
    }

  assert_int_equal(g_plane.putarea(g_dev, 0, UC8253_YRES - 1, 0,
                                   UC8253_XRES - 1, g_picture,
                                   UC8253_ROWSIZE), OK);
}

/* The small change, black, into the frame and into expect */

static void draw_small(FAR uint8_t *expect)
{
  uint8_t black[SMALL_H * SMALL_W / 8];
  fb_coord_t row;

  memset(black, 0, sizeof(black));
  assert_int_equal(g_plane.putarea(g_dev, SMALL_Y, SMALL_Y + SMALL_H - 1,
                                   SMALL_X, SMALL_X + SMALL_W - 1, black,
                                   SMALL_W / 8), OK);

  for (row = SMALL_Y; row < SMALL_Y + SMALL_H; row++)
    {
      memset(expect + row * UC8253_ROWSIZE + SMALL_X / 8, 0, SMALL_W / 8);
    }
}

static void full_refresh(void)
{
  assert_int_equal(g_dev->ioctl(g_dev, UC8253_IOC_FULLREFRESH, 0), OK);
}

/* After a reset, the first refresh asked to be full, as the boot screen's
 * is, is that refresh alone: the picture on the glass at once, not after
 * a refresh to white first, which takes as long again
 */

static void test_first_full(void **state)
{
  reset();
  draw_picture();
  full_refresh();
  assert_int_equal(g_plane.redraw(g_dev), OK);

  assert_int_equal(g_panel.refreshes, 1);
  assert_int_equal(g_panel.partials, 0);
  assert_memory_equal(g_panel.first, g_picture, FRAME_SIZE);
  assert_memory_equal(g_panel.ram[0], g_picture, FRAME_SIZE);
  assert_memory_equal(g_panel.ram[1], g_picture, FRAME_SIZE);
}

/* After a reset, a first refresh not asked to be full still clears the
 * glass first, and then refreshes only what changed
 */

static void test_first_clears(void **state)
{
  uint8_t expect[FRAME_SIZE];

  reset();
  memset(expect, 0xff, sizeof(expect));
  draw_small(expect);
  assert_int_equal(g_plane.redraw(g_dev), OK);

  assert_int_equal(g_panel.refreshes, 2);
  assert_int_equal(g_panel.partials, 1);
  memset(g_picture, 0xff, sizeof(g_picture));
  assert_memory_equal(g_panel.first, g_picture, FRAME_SIZE);
  assert_memory_equal(g_panel.glass, expect, FRAME_SIZE);
}

/* The first full refresh hangs: the next redraw clears first, as after
 * any reset, and still puts the picture on the glass.  A failed refresh
 * leaves the glass unknown: three refreshes, all full, the hung one, the
 * clear to white, the picture.
 */

static void test_first_full_hangs(void **state)
{
  uint8_t white[FRAME_SIZE];

  reset();
  draw_picture();
  full_refresh();
  g_panel.hang = 1;
  assert_int_equal(g_plane.redraw(g_dev), -ETIMEDOUT);
  assert_string_equal(g_panel.kinds, "h");

  assert_int_equal(g_plane.redraw(g_dev), OK);
  assert_int_equal(g_panel.refreshes, 3);
  assert_int_equal(g_panel.partials, 0);
  assert_string_equal(g_panel.kinds, "hff");
  memset(white, 0xff, sizeof(white));
  assert_memory_equal(g_panel.first, white, FRAME_SIZE);
  assert_memory_equal(g_panel.glass, g_picture, FRAME_SIZE);
}

/* After the first full refresh, the glass is known: a change is a partial
 * refresh, and so is the first after the panel's deep sleep, which loses
 * the controller's frames, reloaded from the glass's with no refresh
 */

static void test_first_full_known(void **state)
{
  uint8_t expect[FRAME_SIZE];
  int refreshes;

  reset();
  draw_picture();
  full_refresh();
  assert_int_equal(g_plane.redraw(g_dev), OK);
  refreshes = g_panel.refreshes;

  memcpy(expect, g_picture, sizeof(expect));
  draw_small(expect);
  assert_int_equal(g_plane.redraw(g_dev), OK);
  assert_int_equal(g_panel.refreshes, refreshes + 1);
  assert_int_equal(g_panel.partials, 1);
  assert_memory_equal(g_panel.glass, expect, FRAME_SIZE);

  assert_int_equal(g_dev->setpower(g_dev, 0), OK);
  memset(g_panel.ram, 0, sizeof(g_panel.ram));
  assert_int_equal(g_dev->setpower(g_dev, CONFIG_LCD_MAXPOWER), OK);

  memcpy(expect, g_picture, sizeof(expect));
  assert_int_equal(g_plane.putarea(g_dev, SMALL_Y, SMALL_Y + SMALL_H - 1,
                                   SMALL_X, SMALL_X + SMALL_W - 1,
                                   g_picture + SMALL_Y * UC8253_ROWSIZE +
                                   SMALL_X / 8, UC8253_ROWSIZE), OK);
  assert_int_equal(g_plane.redraw(g_dev), OK);
  assert_int_equal(g_panel.refreshes, refreshes + 2);
  assert_int_equal(g_panel.partials, 2);
  assert_memory_equal(g_panel.glass, expect, FRAME_SIZE);
  assert_memory_equal(g_panel.ram[1], expect, FRAME_SIZE);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_first_full),
    cmocka_unit_test(test_first_clears),
    cmocka_unit_test(test_first_full_hangs),
    cmocka_unit_test(test_first_full_known),
  };

  return cmocka_run_group_tests_name("uc8253", tests, NULL, NULL);
}
