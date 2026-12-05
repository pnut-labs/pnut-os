/****************************************************************************
 * pnut-os/tests/unit/fake_nuttx/nuttx/arch.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The CPU's busy wait: no wait on the computer */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_ARCH_H
#define __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_ARCH_H

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

static inline void up_mdelay(unsigned int milliseconds)
{
  (void)milliseconds;
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_ARCH_H */
