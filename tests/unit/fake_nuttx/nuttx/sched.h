/****************************************************************************
 * pnut-os/tests/unit/fake_nuttx/nuttx/sched.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The scheduler's sleep: no sleep on the computer; the fake panel says
 * at once whether it is busy
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_SCHED_H
#define __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_SCHED_H

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

static inline void nxsched_usleep(unsigned long usec)
{
  (void)usec;
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_SCHED_H */
