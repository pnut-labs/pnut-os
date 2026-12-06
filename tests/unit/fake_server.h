/****************************************************************************
 * pnut-os/tests/unit/fake_server.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_SERVER_H
#define __PNUT_OS_TESTS_UNIT_FAKE_SERVER_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_CONNS      5
#define FAKE_REPLY_MAX  20480

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A server of the test's: it answers each connection in turn with its
 * reply, in pieces of the given size; a stalled one then waits, without
 * closing, until the test ends it
 */

struct fake_server_s
{
  int fd;
  int stop[2];                    /* A pipe: written, the server ends */
  uint16_t port;
  pthread_t thread;
  int conns;
  int piece;                      /* Bytes written at a time; 0: all */
  bool stall[FAKE_CONNS];         /* Wait after the reply, not close */
  bool silent[FAKE_CONNS];        /* No reply at all, then stall */
  char reply[FAKE_CONNS][FAKE_REPLY_MAX];
  size_t len[FAKE_CONNS];
  char request[FAKE_CONNS][1024];

  /* A body of bytes after a connection's reply: a block written so many
   * times; with a gate, it waits after so many of them until the test
   * opens the gate or the client goes away, then writes the rest.  A
   * client gone ends the body.
   */

  FAR const uint8_t *body[FAKE_CONNS];
  size_t body_len[FAKE_CONNS];
  int body_times[FAKE_CONNS];
  int body_gate[FAKE_CONNS];      /* Blocks before the gate; 0: none */
  int gate[2];                    /* A pipe: written, the gate opens */
  int sent[FAKE_CONNS];           /* Blocks written */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The one server, listening on 127.0.0.1 at a port of the system's, for
 * conns connections; its replies are set, then it is started
 */

FAR struct fake_server_s *fake_server_new(int conns);

void fake_server_reply(FAR struct fake_server_s *s, int i,
                       FAR const char *fmt, ...) printf_like(3, 4);

void fake_server_go(FAR struct fake_server_s *s);

/* A body for connection i, its block kept by the test: so many times, a
 * gate after so many (0: none)
 */

void fake_server_body(FAR struct fake_server_s *s, int i,
                      FAR const void *block, size_t len, int times,
                      int gate);

/* Open the gate, once */

void fake_server_open(FAR struct fake_server_s *s);

/* The server, as fake_server_new() last made it */

FAR struct fake_server_s *fake_server(void);

/* Let a stalled connection go, wait for the server to end, close it */

void fake_server_end(FAR struct fake_server_s *s);

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_SERVER_H */
