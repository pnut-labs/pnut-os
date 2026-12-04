/****************************************************************************
 * pnut-os/tests/unit/fake_nuttx/nuttx/debug.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The kernel's log and assertions: the log says nothing, an assertion
 * that fails aborts the test
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_DEBUG_H
#define __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_DEBUG_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <assert.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define DEBUGASSERT(f)  assert(f)
#define gerr(...)       do { } while (0)
#define lcderr(...)     do { } while (0)
#define lcdinfo(...)    do { } while (0)

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_DEBUG_H */
