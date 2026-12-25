/****************************************************************************
 * pnut-os/src/apps/common/appperm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's permissions, asked on the system UI's sheet (appperm.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "appperm.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define APPPERM_TIMEOUT  3000

#define APPPERM_ASK      PNUT_UI_ANSWER_UI_ANSWER_ASK
#define APPPERM_ALLOWED  PNUT_UI_ANSWER_UI_ANSWER_ALLOWED
#define APPPERM_DENIED   PNUT_UI_ANSWER_UI_ANSWER_DENIED

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool appperm_kind_ok(int kind)
{
  return kind >= APPPERM_INTERNET && kind < APPPERM_INTERNET + APPPERM_KINDS;
}

/* An answer, from Ask or Permission: one this code does not know allows
 * nothing
 */

static void appperm_take(FAR struct appperm_s *p, int kind, int answer)
{
  if (answer != APPPERM_ALLOWED && answer != APPPERM_DENIED)
    {
      answer = APPPERM_ASK;
    }

  p->asking[kind - APPPERM_INTERNET] = false;
  p->answer[kind - APPPERM_INTERNET] = answer;
  p->answered(kind, answer, p->arg);
}

static void appperm_replied(FAR struct appperm_s *p, int kind, int status,
                            FAR const pnut_ui_ask_reply_t *out)
{
  if (!p->asking[kind - APPPERM_INTERNET])
    {
      return;                     /* Answered meanwhile, or lost */
    }

  p->failed = status == PNUT_STATUS_TIMEOUT ||
              status == PNUT_STATUS_UNAVAILABLE;
  if (status != PNUT_STATUS_OK || out == NULL)
    {
      appperm_take(p, kind, APPPERM_ASK);
    }
  else if (out->answer != APPPERM_ASK || !out->coming)
    {
      appperm_take(p, kind, out->answer);
    }
}

/* The answer to Ask does not say what was asked: a handler for each */

static void appperm_internet(FAR struct pnut_ui_client_s *client, int status,
                             FAR const pnut_ui_ask_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  appperm_replied(arg, APPPERM_INTERNET, status, out);
}

static void appperm_location(FAR struct pnut_ui_client_s *client, int status,
                             FAR const pnut_ui_ask_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  appperm_replied(arg, APPPERM_LOCATION, status, out);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void appperm_init(FAR struct appperm_s *p, FAR struct pnut_ui_client_s *ui,
                  appperm_answered_t answered, FAR void *arg)
{
  memset(p, 0, sizeof(*p));
  p->ui       = ui;
  p->answered = answered;
  p->arg      = arg;
}

bool appperm_allowed(FAR const struct appperm_s *p, int kind)
{
  return appperm_kind_ok(kind) &&
         p->answer[kind - APPPERM_INTERNET] == APPPERM_ALLOWED;
}

int appperm_ask(FAR struct appperm_s *p, int kind)
{
  pnut_ui_ask_request_t in;
  int ret;

  if (!appperm_kind_ok(kind))
    {
      return -EINVAL;
    }

  if (p->asking[kind - APPPERM_INTERNET])
    {
      return 0;
    }

  memset(&in, 0, sizeof(in));
  in.kind = kind;
  p->asking[kind - APPPERM_INTERNET] = true;
  ret = pnut_ui_ask(p->ui, &in, APPPERM_TIMEOUT, kind == APPPERM_INTERNET ?
                    appperm_internet : appperm_location, p);
  if (ret < 0)
    {
      p->asking[kind - APPPERM_INTERNET] = false;
      p->failed = true;
      return ret;
    }

  return 0;
}

void appperm_event(FAR struct appperm_s *p, FAR const pnut_ui_event_t *ev)
{
  if (ev->which_kind == PNUT_UI_EVENT_PERMISSION_TAG &&
      appperm_kind_ok(ev->kind.permission.kind))
    {
      p->failed = false;
      appperm_take(p, ev->kind.permission.kind, ev->kind.permission.answer);
    }
}

void appperm_lost(FAR struct appperm_s *p)
{
  memset(p->answer, APPPERM_ASK, sizeof(p->answer));
  memset(p->asking, 0, sizeof(p->asking));
}
