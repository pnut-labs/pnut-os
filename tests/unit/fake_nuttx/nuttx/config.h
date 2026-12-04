/****************************************************************************
 * pnut-os/tests/unit/fake_nuttx/nuttx/config.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* NuttX's headers for the UC8253's driver built on the computer
 * (test_uc8253.c): the few it needs from the kernel are faked here, each
 * in its own header's name; the rest, the LCD's, the framebuffer's and
 * the SPI bus's, are NuttX's own, found after the computer's.
 *
 * The configuration: the driver's options as configs/tdeck-max sets
 * them, but for its refresh thread, LCD_UC8253_ASYNC, left out so that a
 * redraw refreshes the panel before it returns.
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_CONFIG_H
#define __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_CONFIG_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <limits.h>                 /* NAME_MAX, for nuttx/fs/ioctl.h */

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CONFIG_LCD                    1
#define CONFIG_LCD_MAXPOWER           1
#define CONFIG_LCD_PACKEDMSFIRST      1
#define CONFIG_LCD_UC8253             1
#define CONFIG_LCD_UC8253_FREQUENCY   10000000
#define CONFIG_LCD_UC8253_PARTIAL     1
#define CONFIG_LCD_UC8253_FASTUPDATE  1
#define CONFIG_SPI_CMDDATA            1
#define CONFIG_SPI_EXCHANGE           1

/* NuttX's sys/types.h gives it; the computer's does not */

#define OK                            0

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_CONFIG_H */
