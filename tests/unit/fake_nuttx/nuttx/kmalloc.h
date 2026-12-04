/****************************************************************************
 * pnut-os/tests/unit/fake_nuttx/nuttx/kmalloc.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The user heap: the computer's */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_KMALLOC_H
#define __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_KMALLOC_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdlib.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define kumm_zalloc(size)  calloc(1, size)
#define kumm_free(mem)     free(mem)

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_KMALLOC_H */
