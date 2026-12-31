/****************************************************************************
 * pnut-os/src/mesh/mesh_who.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <time.h>

#include <pnut/crypto.h>
#include <pnut/msg.h>

#include "mesh_who.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t who_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/****************************************************************************
 * Name: who_told
 ****************************************************************************/

static void who_told(FAR struct pnut_services_client_s *client, int status,
                     FAR const pnut_services_who_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_who_ask_s *ask = arg;
  struct mesh_caller_s caller;
  bool known;

  /* Not found is an answer too: no program's task, and no shell's */

  memset(&caller, 0, sizeof(caller));
  caller.program = "";
  caller.waited  = (uint32_t)(who_now() - ask->came);
  known = status == PNUT_STATUS_NOTFOUND;
  if (status == PNUT_STATUS_OK && out != NULL)
    {
      known            = true;
      caller.program   = out->name;
      caller.shell     = out->shell;
      caller.permitted = out->permitted;
    }

  /* The place is free only once told has returned: what it asks for in turn
   * must not take the body it reads
   */

  if (pnut_endpoint_open(&ask->req.from))
    {
      ask->told(ask->arg, &ask->req, ask->in.bytes, known ? &caller : NULL);
    }

  pnut_wipe(&ask->in, sizeof(ask->in));
  ask->used = false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_who_open, mesh_who_close
 ****************************************************************************/

int mesh_who_open(FAR struct mesh_who_s *who, FAR struct pnut_loop_s *loop,
                  FAR const char *services)
{
  int ret;

  memset(who, 0, sizeof(*who));
  ret = pnut_services_connect(loop, services, NULL, NULL, &who->services);
  who->open = ret >= 0;
  return ret;
}

void mesh_who_close(FAR struct mesh_who_s *who)
{
  if (who->open)
    {
      pnut_services_disconnect(&who->services);
      who->open = false;
    }

  pnut_wipe(who->asks, sizeof(who->asks));
}

/****************************************************************************
 * Name: mesh_who_ask
 ****************************************************************************/

int mesh_who_ask(FAR struct mesh_who_s *who,
                 FAR const struct pnut_request_s *req,
                 FAR const char *permission, FAR const void *in, size_t len,
                 mesh_who_told_t told, FAR void *arg)
{
  FAR struct mesh_who_ask_s *ask = NULL;
  pnut_services_who_request_t question;
  int ret;
  int i;

  if (!who->open)
    {
      return -ENOTCONN;
    }

  if (len > sizeof(ask->in))
    {
      return -E2BIG;
    }

  for (i = 0; i < MESH_WHO_ASKS && ask == NULL; i++)
    {
      if (!who->asks[i].used)
        {
          ask = &who->asks[i];
        }
    }

  if (ask == NULL)
    {
      return -EBUSY;
    }

  /* Taken before the question goes: when the connection fails under it,
   * those that wait already are told from inside that call
   */

  ask->used = true;
  ask->came = who_now();
  ask->req  = *req;
  ask->told = told;
  ask->arg  = arg;
  if (len > 0)
    {
      memcpy(ask->in.bytes, in, len);
    }

  memset(&question, 0, sizeof(question));
  question.pid = req->pid;
  strlcpy(question.permission, permission, sizeof(question.permission));
  ret = pnut_services_who(&who->services, &question, MESH_WHO_MS, who_told,
                          ask);
  if (ret < 0)
    {
      pnut_wipe(&ask->in, sizeof(ask->in));
      ask->used = false;
    }

  return ret < 0 ? ret : 0;
}
