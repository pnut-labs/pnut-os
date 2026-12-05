/****************************************************************************
 * pnut-os/tests/unit/fake_nuttx/nuttx/mutex.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The driver's locks, for one thread: taking one already held, or giving
 * one back that is not, aborts the test, as it would hang or break the
 * driver on the device
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_MUTEX_H
#define __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_MUTEX_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <assert.h>
#include <stdbool.h>

/****************************************************************************
 * Public Types
 ****************************************************************************/

typedef bool mutex_t;

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

static inline int nxmutex_init(mutex_t *mutex)
{
  *mutex = false;
  return 0;
}

static inline int nxmutex_lock(mutex_t *mutex)
{
  assert(!*mutex);
  *mutex = true;
  return 0;
}

static inline int nxmutex_unlock(mutex_t *mutex)
{
  assert(*mutex);
  *mutex = false;
  return 0;
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_NUTTX_NUTTX_MUTEX_H */
