/****************************************************************************
 * pnut-os/src/system/states.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_STATES_H
#define __PNUT_OS_SYSTEM_STATES_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/service.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/services.pb.h"
#include "pnut/services.pnut.h"
#include "pnut/services.topics.h"
#include "programs.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The service's socket, in the run directory */

#define STATES_SERVICE    "services"

/* NxInit's names, without their NUL (NXINIT_SERVICE_NAME_MAX less one), and
 * its lines (NXINIT_CONTROL_LINE_MAX, in its control.h)
 */

#define STATES_NAME_MAX   63
#define STATES_LINE_MAX   128

/* Commands sent to NxInit and not answered yet; pids NxInit said are no
 * service's, remembered so as not to ask again
 */

#define STATES_PENDING    (PROGRAMS_MAX + 8)
#define STATES_STRANGERS  8

/* How long the caller lookup waits for NxInit, in milliseconds; after it
 * failed, it does not ask again for as long
 */

#define STATES_ASK_MS     1000

/* How many of a task's ancestors the lookup of the program that started
 * it goes through, from its parent up: for a command, the shell it was
 * typed in, adb's daemon that started that shell, and two more
 */

#define STATES_ORIGIN_DEPTH 4

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Service states (RFC 0006): a module of the system program that watches
 * NxInit's services on its control socket, publishes their changes on the
 * services topic, serves pnut.Services, and tells the program's other
 * modules which program a task is.
 */

/* The programs asked to stop have stopped, or the wait is over: how many
 * still run
 */

typedef CODE void (*states_halted_t)(FAR void *arg, int running);

/* Every program of the table that NxInit has has been ready for
 * config.ready_hold ms.  Zero (OK): done, not told again; a negated
 * errno value: told again once they have been ready as long again.
 */

typedef CODE int (*states_ready_t)(FAR void *arg);

/* A task's parent, or -1 when it cannot be told */

typedef CODE pid_t (*states_parent_t)(pid_t pid);

struct states_config_s
{
  FAR const char *initctl;        /* NxInit's control socket, or NULL */
  FAR const char *programs;       /* The programs' table (programs.h) */
  uint8_t services;               /* NxInit's services, at most */
  uint8_t conns;                  /* Connections at once; 0: the library's
                                   * (CONFIG_PNUT_LIB_CONNS) */
  states_parent_t parent;         /* NULL: from /proc */

  /* The developer's shells, by their programs' names, separated by
   * spaces: Who tells a command typed in one as the shell's (RFC 0025).
   * NULL or empty: none.
   */

  FAR const char *shells;

  /* Told once every program of the table that NxInit has has been
   * ready for ready_hold ms, the point at which the firmware on trial
   * is confirmed (RFC 0013): long enough to see a program that crashes
   * soon after saying it is ready.  NULL: not told.
   */

  states_ready_t ready;
  FAR void *ready_arg;
  uint32_t ready_hold;
};

struct states_service_s
{
  char name[STATES_NAME_MAX + 1];
  uint8_t state;                  /* pnut_service_state_state_t */
  bool seen;                      /* In the list being read */

  /* Changed by Who, not yet published: NxInit's next line about the
   * service publishes it, though that line is the same.  A start held on
   * a whole watch waits for the line with its task: one with another
   * task, or none, is older, and is published unless it is the same as
   * the last NxInit showed
   */

  bool held;

  /* A start held when a whole watch was lost: NxInit's lines from then on
   * are newer than what Who found, which is published before one that
   * has the service stopped, restarting or with another task, and before
   * a whole list that does not name it
   */

  bool early;
  pid_t pid;                      /* 0 when not running */

  /* While held: the state and task NxInit showed last, as the table had
   * them when Who changed it, then as each older line published has them
   */

  uint8_t shown;                  /* pnut_service_state_state_t */
  pid_t shown_pid;

  /* The state and task the services topic carried last about the
   * service, once it has: not the table, which may hold what Who found,
   * unpublished, or what the first list showed, never published
   */

  bool told;
  uint8_t told_state;             /* pnut_service_state_state_t */
  pid_t told_pid;
};

enum states_command_e
{
  STATES_WATCH = 0,
  STATES_LIST,
  STATES_START,
  STATES_STOP,
  STATES_HALT,                    /* A stop of its own: states_halt() */
};

/* A command sent to NxInit: its answers come in the commands' order */

struct states_command_s
{
  uint8_t kind;
  struct pnut_request_s req;      /* START, STOP: the request to answer */
};

struct states_s
{
  struct pnut_module_s module;    /* First: the module is the states */
  struct states_config_s config;
  struct programs_s programs;

  /* NxInit's services, in the order of their names */

  FAR struct states_service_s *services;
  uint8_t nservices;

  /* The watch on NxInit's control socket */

  int fd;                         /* -1 when not connected */
  FAR struct pnut_timer_s *timer; /* Kept: the next try */
  uint32_t backoff;
  bool version;                   /* NxInit's version line has come */
  bool listed;                    /* The first whole list ever has come */
  bool current;                   /* A whole list has come on this watch */
  bool warned;                    /* A lost watch was logged */
  bool all_ready;                 /* config.ready was told, and done */

  /* Running while every program is ready: config.ready_hold */

  FAR struct pnut_timer_s *ready_timer;
  uint16_t listing;               /* Lines of a list still to come */
  uint16_t len;
  char in[STATES_LINE_MAX];
  struct states_command_s pending[STATES_PENDING];
  uint8_t head;
  uint8_t npending;

  pid_t strangers[STATES_STRANGERS];
  uint8_t nextstranger;
  int64_t holdoff;                /* No asking NxInit before, in ms */

  /* A name NxInit gave, when the table had no room for it */

  char asked[STATES_NAME_MAX + 1];

  struct pnut_services_server_s server;
  bool serving;
  FAR struct pnut_publisher_s *changes;
  uint32_t seq;

  /* The programs stopping: states_halt() */

  states_halted_t halted;
  FAR void *halted_arg;
  FAR const char *halt_except;
  FAR struct pnut_timer_s *halt_timer;

  union
  {
    pnut_services_page_t page;
    pnut_service_state_t state;
    pnut_services_who_reply_t who;
  } out;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: states_init
 *
 * Description:
 *   Set up the module, to be added to the program's loop; the
 *   configuration's strings are kept, not copied.
 *
 ****************************************************************************/

void states_init(FAR struct states_s *states,
                 FAR const struct states_config_s *config);

/****************************************************************************
 * Name: states_deinit
 ****************************************************************************/

void states_deinit(FAR struct states_s *states);

/****************************************************************************
 * Name: states_who
 *
 * Description:
 *   Which service of NxInit's a task is: for a program, its name (RFC
 *   0007).  A task the watch has not shown yet, such as a program just
 *   started, is asked of NxInit directly, waiting STATES_ASK_MS at most.
 *
 * Returned Value:
 *   Zero (OK), with *namep valid until the next call or until the loop
 *   runs on; -ESRCH for a task that is no running service's, or whose
 *   name cannot be a program's; -EAGAIN when NxInit cannot tell now.
 *
 ****************************************************************************/

int states_who(FAR struct states_s *states, pid_t pid,
               FAR const char **namep);

/****************************************************************************
 * Name: states_origin
 *
 * Description:
 *   The program that started a task which is no service itself: the
 *   first among its parent, the parent's parent and so on, at most
 *   STATES_ORIGIN_DEPTH, that is a program.  A command typed in a shell
 *   is the shell's.  Parents that are no program are remembered as
 *   strangers, as callers are.
 *
 * Returned Value:
 *   As states_who(): zero (OK), with *namep valid until the next call or
 *   until the loop runs on; -ESRCH when no parent is a program, or one
 *   cannot be told; -EAGAIN when NxInit cannot tell now.
 *
 ****************************************************************************/

int states_origin(FAR struct states_s *states, pid_t pid,
                  FAR const char **namep);

/****************************************************************************
 * Name: states_runs
 *
 * Description:
 *   Whether a program runs a service, by the programs' table.
 *
 ****************************************************************************/

bool states_runs(FAR struct states_s *states, FAR const char *program,
                 FAR const char *service);

/****************************************************************************
 * Name: states_halt
 *
 * Description:
 *   Ask NxInit to stop every program of the programs' table that runs,
 *   except one, and call done once they have stopped, or once wait ms are
 *   over: Power stops them before it powers the device off, so that each
 *   finishes what has to end in order (RFC 0030: the modem powered down).
 *   Services that are no program, the shells among them, are left.  except
 *   is kept, not copied.
 *
 * Returned Value:
 *   Zero (OK), and done is called later; -EBUSY while one is under way;
 *   -ENOTCONN without NxInit; -EBUSY with no timer left.
 *
 ****************************************************************************/

int states_halt(FAR struct states_s *states, FAR const char *except,
                uint32_t wait, states_halted_t done, FAR void *arg);

#endif /* __PNUT_OS_SYSTEM_STATES_H */
