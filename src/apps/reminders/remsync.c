/****************************************************************************
 * pnut-os/src/apps/reminders/remsync.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Reminders' alarms (Rem 5, reminders.md's Due alerts; Time's alarms,
 * T-A): what Time holds for the app made what the reminders want
 * (remalert.c's plan, the nearest 32 to come).  Time's are listed, a page
 * at a time; then each one held that is not wanted, or not as wanted, is
 * cancelled or set again, and each wanted one Time lacks is set: one
 * request at a time.  A sync asked for while one runs runs again after
 * it; an app asked to stop waits for it (remapp_finish).  A label, a
 * reminder's title, is never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>

#include "remapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define REMSYNC_TIMEOUT  5000

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void remsync_next(FAR struct remapp_s *d);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void remsync_end(FAR struct remapp_s *d)
{
  d->syncing = false;
  if (d->sync_again)
    {
      d->sync_again = false;
      remapp_sync(d);
    }

  if (!d->syncing && d->ending)
    {
      pnut_module_finished(&d->module);   /* Asked to stop meanwhile */
    }
}

static void remsync_set_done(FAR struct pnut_alarms_client_s *client,
                             int status, FAR const pnut_alarms_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "alarm not set: %d, %u",
               status, err != NULL ? (unsigned)err->code : 0);
    }

  remsync_next(d);
}

static void remsync_cancel_done(FAR struct pnut_alarms_client_s *client,
                                int status,
                                FAR const pnut_alarms_reply_t *out,
                                FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  if (status != PNUT_STATUS_OK && status != PNUT_STATUS_NOTFOUND)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "alarm not removed: %d",
               status);
    }

  remsync_next(d);
}

/* The next step, or the end */

static void remsync_next(FAR struct remapp_s *d)
{
  FAR const struct remapp_op_s *op;
  pnut_alarms_id_request_t in;
  int ret;

  while (d->op < d->nops)
    {
      op = &d->ops[d->op++];
      if (op->cancel)
        {
          memset(&in, 0, sizeof(in));
          in.id = op->id;
          ret = pnut_alarms_cancel(&d->alarms, &in, REMSYNC_TIMEOUT,
                                   remsync_cancel_done, d);
        }
      else
        {
          d->alarm = d->want[op->want];
          ret = pnut_alarms_set(&d->alarms, &d->alarm, REMSYNC_TIMEOUT,
                                remsync_set_done, d);
        }

      if (ret >= 0)
        {
          return;
        }

      pnut_log(&d->module, PNUT_LOG_WARNING, "alarm not asked: %d", ret);
    }

  remsync_end(d);
}

/* What Time holds known: the steps worked out, then taken */

static void remsync_plan(FAR struct remapp_s *d)
{
  FAR struct remapp_op_s *op;
  bool found;
  uint8_t i;
  uint8_t k;

  d->nwant = remalert_plan(&d->store, &d->tz, remapp_now(d), d->want,
                           REMALERT_SLOTS);
  d->nops = 0;
  d->op = 0;

  /* Each held: kept as it is, set again, or cancelled */

  for (i = 0; i < d->nheld; i++)
    {
      found = false;
      for (k = 0; k < d->nwant && !found; k++)
        {
          if (d->want[k].id == d->held[i].id)
            {
              found = true;
              if (!remalert_same(&d->held[i], &d->want[k]))
                {
                  op = &d->ops[d->nops++];
                  op->cancel = false;
                  op->id = d->want[k].id;
                  op->want = k;
                }
            }
        }

      if (!found)
        {
          op = &d->ops[d->nops++];
          op->cancel = true;
          op->id = d->held[i].id;
        }
    }

  /* Each wanted that Time lacks */

  for (k = 0; k < d->nwant; k++)
    {
      found = false;
      for (i = 0; i < d->nheld && !found; i++)
        {
          found = d->held[i].id == d->want[k].id;
        }

      if (!found)
        {
          op = &d->ops[d->nops++];
          op->cancel = false;
          op->id = d->want[k].id;
          op->want = k;
        }
    }

  /* Cancels first, so that Time's 32 have room for the sets */

  for (i = 1; i < d->nops; i++)
    {
      struct remapp_op_s t = d->ops[i];

      k = i;
      while (k > 0 && t.cancel && !d->ops[k - 1].cancel)
        {
          d->ops[k] = d->ops[k - 1];
          k--;
        }

      d->ops[k] = t;
    }

  remsync_next(d);
}

static void remsync_list(FAR struct remapp_s *d,
                         FAR const pnut_alarm_t *after);

static void remsync_listed(FAR struct pnut_alarms_client_s *client,
                           int status, FAR const pnut_alarms_page_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct remapp_s *d = arg;
  int i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "alarms not listed: %d",
               status);
      remsync_end(d);
      return;
    }

  for (i = 0; i < out->alarms_count && d->nheld < REMALERT_SLOTS; i++)
    {
      d->held[d->nheld++] = out->alarms[i];
    }

  if (out->more && out->alarms_count > 0 && d->nheld < REMALERT_SLOTS)
    {
      remsync_list(d, &out->alarms[out->alarms_count - 1]);
      return;
    }

  remsync_plan(d);
}

/* A page of Time's alarms for the app: the first, or the one after an
 * alarm, named by its app (Time's name for the app) and its id
 */

static void remsync_list(FAR struct remapp_s *d,
                         FAR const pnut_alarm_t *after)
{
  pnut_alarms_list_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  if (after != NULL)
    {
      strlcpy(in.after_app, after->app, sizeof(in.after_app));
      in.after_id = after->id;
    }

  ret = pnut_alarms_list(&d->alarms, &in, REMSYNC_TIMEOUT, remsync_listed,
                         d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "alarms not listed: %d", ret);
      remsync_end(d);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void remapp_sync(FAR struct remapp_s *d)
{
  if (!d->loaded || d->unread || !d->alarms_open || !d->zoned)
    {
      return;                     /* Once Time's alarms and the zone are
                                   * there; never from reminders not read */
    }

  if (d->syncing)
    {
      d->sync_again = true;
      return;
    }

  d->syncing = true;
  d->nheld = 0;
  remsync_list(d, NULL);
}
