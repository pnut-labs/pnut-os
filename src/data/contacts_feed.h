/****************************************************************************
 * pnut-os/src/data/contacts_feed.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_DATA_CONTACTS_FEED_H
#define __PNUT_OS_DATA_CONTACTS_FEED_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>

#include "pnut/telephony.pnut.h"
#include "pnut/telephony.topics.h"

#include "contacts.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The call history fed from Telephony (RFC 0030's call topic and
 * CallInfo; RFC 0038): each call that ends goes into Contacts once, with
 * its number
 */

struct cfeed_s
{
  struct pnut_module_s module;    /* First: the library's */
  FAR struct contacts_s *contacts;
  FAR const char *telephony;      /* Telephony's service */
  struct pnut_telephony_client_s tel;
  struct pnut_telephony_call_reader_s reader;
  bool tel_open;
  bool reading;

  /* When it started (ms of the monotonic clock, the topic's): a call
   * that ended before it was kept by the program's last run, or missed
   */

  uint64_t since;
  uint32_t fed;                   /* The last call kept */

  /* The call the topic tells of: its id and when it began (Telephony
   * started again counts from 1 again), its number once CallInfo told it
   * (empty: withheld, or not told yet), a CallInfo out
   */

  uint32_t id;
  int64_t began;
  bool known;
  bool asking;
  char number[sizeof(((FAR pnut_telephony_call_info_t *)0)->number)];

  /* Ended, waiting for its number: whether the ask out was sent once it
   * ended, whether a failed one was asked again, the timer that will
   */

  bool waiting;
  bool final;
  bool retried;
  FAR struct pnut_timer_s *retry;
  pnut_telephony_call_t ended;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: cfeed_init
 *
 * Description:
 *   The feed, a module to add to the data program's loop after Contacts:
 *   it reads Telephony's call topic, asks its number of Telephony's
 *   CallInfo (on the service named), and gives each call that ended,
 *   once, to contacts_call(): in, out, answered and for how long, missed,
 *   declined, or not answered.  A call that ended before the module
 *   started is not given (the topic keeps the last one).  No number is
 *   logged.
 *
 ****************************************************************************/

void cfeed_init(FAR struct cfeed_s *f, FAR struct contacts_s *contacts,
                FAR const char *telephony);

/****************************************************************************
 * Name: cfeed_to_call
 *
 * Description:
 *   A call of the topic that ended, as the history keeps it.
 *
 ****************************************************************************/

void cfeed_to_call(FAR const pnut_telephony_call_t *in,
                   FAR const char *number, FAR pnut_contacts_call_t *out);

#endif /* __PNUT_OS_DATA_CONTACTS_FEED_H */
