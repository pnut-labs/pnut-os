/****************************************************************************
 * pnut-os/src/data/contacts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Contacts (RFC 0038): the address book and the call history, served to
 * the programs with the permission each request needs, and to the
 * developer's shell.  The store's files are read at start on a worker;
 * List, a number's Match and Calls answer from memory after that, and every
 * other job goes to the workers one at a time, answered once it is on
 * flash.  Names, numbers and nodes' ids are never logged (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>
#include <pnut/worker.h>

#include "contacts.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CT_CODE(name)  PNUT_CONTACTS_ERROR_CODE_##name

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void ct_next(FAR struct contacts_s *c);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: ct_from_work
 *
 * Description:
 *   The module whose work a job had.
 *
 ****************************************************************************/

static FAR struct contacts_s *ct_from_work(FAR void *arg)
{
  return (FAR struct contacts_s *)((FAR char *)arg -
                                   offsetof(struct contacts_s, work));
}

/****************************************************************************
 * Name: ct_fail
 ****************************************************************************/

static void ct_fail(FAR struct contacts_s *c,
                    FAR const struct pnut_request_s *req, int status,
                    uint32_t code, FAR const char *text)
{
  pnut_contacts_fail(&c->server, req, status, code, text);
}

/****************************************************************************
 * Name: ct_now, ct_now_ms, ct_cutoff
 *
 * Description:
 *   The device's clock, in seconds and in ms since 1970; the oldest a
 *   call kept may be now.
 *
 ****************************************************************************/

static int64_t ct_now(void)
{
  return (int64_t)time(NULL);
}

static int64_t ct_now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t ct_cutoff(FAR struct contacts_s *c)
{
  return ccalls_cutoff(ct_now(), c->clock_set);
}

/****************************************************************************
 * Name: ct_publish
 *
 * Description:
 *   That contacts or calls changed, on the contacts topic: the counts
 *   only.
 *
 ****************************************************************************/

static void ct_publish(FAR struct contacts_s *c, bool contacts, bool calls)
{
  pnut_contacts_change_t msg;
  int ret;

  c->seq_contacts += contacts ? 1 : 0;
  c->seq_calls    += calls ? 1 : 0;
  if (c->changes == NULL)
    {
      return;
    }

  memset(&msg, 0, sizeof(msg));
  msg.contacts = c->seq_contacts;
  msg.calls    = c->seq_calls;
  ret = pnut_contacts_change_publish(c->changes, &msg);
  if (ret < 0)
    {
      pnut_log(&c->module, PNUT_LOG_WARNING,
               "Cannot announce a change: %d", ret);
    }
}

/****************************************************************************
 * Name: ct_slot
 *
 * Description:
 *   A place at the back of the queue for a job, cleared, to be filled
 *   there.  A caller's leaves room for Contacts' own, a call ended above
 *   all.
 *
 ****************************************************************************/

static FAR struct contacts_job_s *ct_slot(FAR struct contacts_s *c,
                                          bool own)
{
  FAR struct contacts_job_s *job;

  if (c->count >= (own ? CONTACTS_QUEUE : CONTACTS_QUEUE - CONTACTS_OWN))
    {
      return NULL;
    }

  job = &c->queue[(c->head + c->count) % CONTACTS_QUEUE];
  c->count++;
  memset(job, 0, sizeof(*job));
  return job;
}

/****************************************************************************
 * Name: ct_own
 *
 * Description:
 *   One of Contacts' own jobs queued.
 *
 ****************************************************************************/

static int ct_own(FAR struct contacts_s *c, uint8_t kind,
                  FAR const pnut_contacts_call_t *call)
{
  FAR struct contacts_job_s *job = ct_slot(c, true);

  if (job == NULL)
    {
      return -EBUSY;
    }

  job->kind = kind;
  if (call != NULL)
    {
      job->in.call = *call;
    }

  return OK;
}

/****************************************************************************
 * Name: ct_work_free
 *
 * Description:
 *   What a job's work holds given back: a load's memory.
 *
 ****************************************************************************/

static void ct_work_free(FAR struct contacts_s *c)
{
  if (c->work_kind == CONTACTS_WORK_LOAD)
    {
      cstore_free(&c->work.load.store);
      ccalls_free(&c->work.load.calls);
    }

  c->work_kind = CONTACTS_WORK_NONE;
}

/****************************************************************************
 * Name: ct_*_run
 *
 * Description:
 *   The jobs, on a worker: each given its part of the work.
 *
 ****************************************************************************/

static void ct_load_run(FAR void *arg)
{
  FAR struct contacts_load_s *load = arg;

  load->ret = cstore_load(&load->store);
  if (load->ret == OK)
    {
      load->ret = ccalls_load(&load->calls, load->cutoff);
    }
}

static void ct_put_run(FAR void *arg)
{
  cstore_put_run((FAR struct cstore_put_s *)arg);
}

static void ct_delete_run(FAR void *arg)
{
  cstore_delete_run((FAR struct cstore_del_s *)arg);
}

static void ct_get_run(FAR void *arg)
{
  cstore_get_run((FAR struct cstore_get_s *)arg);
}

static void ct_add_run(FAR void *arg)
{
  ccalls_add_run((FAR struct ccalls_add_s *)arg);
}

static void ct_clear_run(FAR void *arg)
{
  ccalls_clear_run((FAR struct ccalls_clear_s *)arg);
}

static void ct_node_run(FAR void *arg)
{
  cstore_node_run((FAR struct cstore_node_s *)arg);
}

static void ct_part_run(FAR void *arg)
{
  cstore_part_run((FAR struct cstore_part_s *)arg);
}

/****************************************************************************
 * Name: ct_load, ct_retry
 *
 * Description:
 *   The store's files read on a worker: at start, and again after a
 *   failure, longer each time, so that a store read wrong for a moment
 *   comes right without a restart.
 *
 ****************************************************************************/

static void ct_loaded(FAR struct pnut_loop_s *loop, FAR void *arg);

static uint32_t ct_retry_ms(FAR struct contacts_s *c)
{
  uint32_t ms = c->config.retry != 0 ? c->config.retry : CONTACTS_RETRY;

  return ms << (c->retries < 4 ? c->retries : 4);
}

static int ct_load(FAR struct contacts_s *c)
{
  int ret;

  memset(&c->work.load, 0, sizeof(c->work.load));
  cstore_init(&c->work.load.store, c->config.dir, c->config.country,
              c->store.max);
  ccalls_init(&c->work.load.calls, c->config.dir, c->calls.max);
  c->work.load.cutoff = ct_cutoff(c);
  c->work_kind = CONTACTS_WORK_LOAD;
  ret = pnut_job_submit(c->module.loop, ct_load_run, ct_loaded,
                        &c->work.load);
  if (ret < 0)
    {
      ct_work_free(c);
      return ret;
    }

  c->working = true;
  return OK;
}

static void ct_retry(FAR struct pnut_loop_s *loop,
                     FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct contacts_s *c = arg;

  c->retry = NULL;
  if (c->stopped)
    {
      return;
    }

  if (c->working || ct_load(c) < 0)
    {
      if (pnut_timer_start(loop, ct_retry_ms(c), 0, ct_retry, c,
                           &c->retry) < 0)
        {
          c->retry = NULL;
        }
    }
}

/****************************************************************************
 * Name: ct_loaded
 *
 * Description:
 *   The store's files read: memory taken, the module ready.  A store that
 *   cannot be read fails every request that needs it, until it is read.
 *
 ****************************************************************************/

static void ct_loaded(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct contacts_s *c = ct_from_work(arg);

  c->working = false;
  if (c->stopped)
    {
      ct_work_free(c);
      return;
    }

  c->loaded = true;
  if (c->work.load.ret < 0)
    {
      pnut_log(&c->module, c->failed ? PNUT_LOG_DEBUG : PNUT_LOG_ERROR,
               "Cannot read the store: %d; again in %" PRIu32 " ms",
               c->work.load.ret, ct_retry_ms(c));
      ct_work_free(c);
      c->failed = true;
      if (c->retry == NULL &&
          pnut_timer_start(loop, ct_retry_ms(c), 0, ct_retry, c,
                           &c->retry) < 0)
        {
          c->retry = NULL;
        }

      if (c->retries < UINT8_MAX)
        {
          c->retries++;
        }
    }
  else
    {
      cstore_move(&c->store, &c->work.load.store);
      ccalls_move(&c->calls, &c->work.load.calls);
      c->work_kind = CONTACTS_WORK_NONE;
      c->failed    = false;
      c->retries   = 0;
      pnut_log(&c->module, PNUT_LOG_INFO,
               "The store: %" PRIu32 " contacts, %" PRIu32 " calls",
               c->store.count, c->calls.count);
      if (c->store.rebuilt > 0 && c->store.count > 0)
        {
          pnut_log(&c->module, PNUT_LOG_WARNING,
                   "%" PRIu32 " indexes made again", c->store.rebuilt);
        }

      if (c->store.bad + c->calls.bad > 0)
        {
          pnut_log(&c->module, PNUT_LOG_WARNING,
                   "%" PRIu32 " files and %" PRIu32 " records could not "
                   "be read", c->store.bad, c->calls.bad);
        }

      if (c->clock_set)
        {
          ct_own(c, CONTACTS_EXPIRE, NULL);
        }
    }

  if (!c->module.ready)
    {
      pnut_module_ready(&c->module);
    }

  ct_publish(c, true, true);
  ct_next(c);
}

/****************************************************************************
 * Name: ct_status
 *
 * Description:
 *   A store's error as an answer's status and code.
 *
 ****************************************************************************/

static void ct_status(FAR struct contacts_s *c,
                      FAR const struct pnut_request_s *req, int ret)
{
  switch (ret)
    {
      case -EINVAL:
        ct_fail(c, req, PNUT_STATUS_INVALID, CT_CODE(INVALID),
                "nothing to keep, a bad number or node, or two things at "
                "once");
        break;

      case -ENOENT:
        ct_fail(c, req, PNUT_STATUS_NOTFOUND, CT_CODE(NOT_FOUND),
                "no such contact or call");
        break;

      case -ESTALE:
        ct_fail(c, req, PNUT_STATUS_INVALID, CT_CODE(CHANGED),
                "the contact changed since");
        break;

      case -ENOSPC:
        ct_fail(c, req, PNUT_STATUS_UNAVAILABLE, CT_CODE(FULL),
                "as many contacts as are kept");
        break;

      case -EBUSY:
        ct_fail(c, req, PNUT_STATUS_BUSY, CT_CODE(NONE),
                "the workers are busy");
        break;

      default:
        ct_fail(c, req, PNUT_STATUS_INTERNAL, CT_CODE(STORE),
                "the store failed");
        break;
    }
}

/****************************************************************************
 * Name: ct_done
 *
 * Description:
 *   A job's work done on a worker: memory changed to match the flash,
 *   the change announced, the caller answered.
 *
 ****************************************************************************/

static void ct_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct contacts_s *c = ct_from_work(arg);
  FAR struct contacts_job_s *job = &c->current;
  FAR const struct cstore_entry_s *e;
  FAR const pnut_contacts_call_t *call;
  struct contacts_missed_s missed;
  pnut_contacts_put_t put;
  pnut_contacts_reply_t reply;
  uint32_t kept;
  bool callers;
  int ret = OK;

  c->working = false;
  if (c->stopped)
    {
      c->work_kind = CONTACTS_WORK_NONE;
      return;
    }

  memset(&reply, 0, sizeof(reply));
  switch (c->work_kind)
    {
      case CONTACTS_WORK_PUT:
        ret = c->work.put.ret;
        if (ret == OK)
          {
            cstore_put_commit(&c->store, &c->work.put);
            ct_publish(c, true, false);
            pnut_log(&c->module, PNUT_LOG_DEBUG, "Contact %" PRIu32 " %s",
                     c->work.put.contact.id,
                     c->work.put.add ? "added" : "replaced");
            memset(&put, 0, sizeof(put));
            put.id       = c->work.put.contact.id;
            put.revision = c->work.put.contact.revision;
            pnut_contacts_put_reply(&c->server, &job->req, PNUT_STATUS_OK,
                                    &put);
          }
        break;

      case CONTACTS_WORK_DELETE:
        ret = c->work.del.ret;
        if (ret == OK)
          {
            cstore_delete_commit(&c->store, c->work.del.id);
            ct_publish(c, true, false);
            pnut_log(&c->module, PNUT_LOG_DEBUG,
                     "Contact %" PRIu32 " deleted", c->work.del.id);
            pnut_contacts_delete_reply(&c->server, &job->req,
                                       PNUT_STATUS_OK, &reply);
          }
        break;

      case CONTACTS_WORK_GET:
        ret = c->work.get.ret;
        if (ret == OK)
          {
            pnut_contacts_get_reply(&c->server, &job->req, PNUT_STATUS_OK,
                                    &c->work.get.contact);
          }
        break;

      case CONTACTS_WORK_PART:
        pnut_contacts_match_part_reply(&c->server, &job->req,
                                       PNUT_STATUS_OK,
                                       &c->work.part.page);
        break;

      case CONTACTS_WORK_NODE:
        ret = c->work.node.ret;
        if (ret == OK)
          {
            pnut_contacts_match_reply(&c->server, &job->req,
                                      PNUT_STATUS_OK, &c->work.node.match);
          }
        break;

      case CONTACTS_WORK_ADD:
        ret = c->work.add.ret;
        if (ret < 0)
          {
            break;
          }

        if (job->kind == CONTACTS_FORGET)
          {
            ccalls_forget_commit(&c->calls, c->work.add.rec.kind.forget);
            ct_publish(c, false, true);
            pnut_contacts_forget_call_reply(&c->server, &job->req,
                                            PNUT_STATUS_OK, &reply);
            break;
          }

        call = &c->work.add.rec.kind.call;
        ccalls_call_commit(&c->calls, &c->work.add);
        ct_publish(c, false, true);
        pnut_log(&c->module, PNUT_LOG_DEBUG,
                 "Call %" PRIu32 " kept: direction %d, result %d",
                 call->id, (int)call->direction, (int)call->result);
        if (call->direction == PNUT_CONTACTS_CALL_DIRECTION_IN &&
            call->result == PNUT_CONTACTS_CALL_RESULT_MISSED &&
            c->config.missed != NULL)
          {
            e = cstore_find(&c->store, call->contact);
            memset(&missed, 0, sizeof(missed));
            missed.call    = call->id;
            missed.contact = e != NULL ? e->id : 0;
            missed.name    = e != NULL ? e->name : "";
            missed.number  = call->number;
            missed.began   = call->began;
            c->config.missed(c->config.missed_arg, &missed);
          }
        break;

      case CONTACTS_WORK_CLEAR:

        /* Calls past 90 days leave memory even when their months could
         * not be removed: they are passed over all the same
         */

        ret  = c->work.clear.ret;
        kept = c->calls.count;
        if (ret == OK || !c->work.clear.all)
          {
            ccalls_clear_commit(&c->calls, &c->work.clear);
          }

        if (c->calls.count != kept)
          {
            ct_publish(c, false, true);
          }

        if (ret == OK && job->answer)
          {
            pnut_contacts_forget_call_reply(&c->server, &job->req,
                                            PNUT_STATUS_OK, &reply);
          }
        break;

      default:
        break;
    }

  c->work_kind = CONTACTS_WORK_NONE;
  if (ret < 0)
    {
      /* -EINVAL is the caller's from Put alone, a node's id; from any other
       * job it is the store's, as a damaged file is for Get
       */

      callers = ret == -ESTALE || ret == -ENOENT ||
                (ret == -EINVAL && job->kind == CONTACTS_PUT);
      pnut_log(&c->module, callers ? PNUT_LOG_DEBUG : PNUT_LOG_WARNING,
               "A job of kind %d failed: %d", (int)job->kind, ret);

      /* The flash's own errors, a full one's too, are the store's */

      if (job->answer)
        {
          ct_status(c, &job->req, callers ? ret : -EIO);
        }
    }

  ct_next(c);
}

/****************************************************************************
 * Name: ct_submit
 *
 * Description:
 *   The current job's work to the workers.
 *
 ****************************************************************************/

static void ct_submit(FAR struct contacts_s *c, uint8_t work,
                      pnut_job_run_t run, FAR void *arg)
{
  int ret;

  c->work_kind = work;
  ret = pnut_job_submit(c->module.loop, run, ct_done, arg);
  if (ret < 0)
    {
      c->work_kind = CONTACTS_WORK_NONE;
      pnut_log(&c->module, PNUT_LOG_WARNING, "Cannot submit a job: %d",
               ret);
      if (c->current.answer)
        {
          ct_status(c, &c->current.req, -EBUSY);
        }

      return;
    }

  c->working = true;
}

/****************************************************************************
 * Name: ct_calls
 *
 * Description:
 *   A page of the call history, each call named by its contact now: the
 *   one matched when it came, or, gone or none, the number's now.
 *
 ****************************************************************************/

static void ct_calls(FAR struct contacts_s *c,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_contacts_calls_request_t *in)
{
  FAR pnut_contacts_calls_t *out = &c->answer.calls;
  FAR const struct cstore_entry_s *e;
  FAR pnut_contacts_call_t *call;
  pnut_contacts_match_t m;
  pb_size_t i;

  if (ccalls_page(&c->calls, in, c->store.country, ct_cutoff(c), out) < 0)
    {
      ct_status(c, req, -EINVAL);
      return;
    }

  for (i = 0; i < out->calls_count; i++)
    {
      call = &out->calls[i];
      e = call->contact != 0 ? cstore_find(&c->store, call->contact) :
          NULL;
      if (e == NULL)
        {
          cstore_match(&c->store, call->number, &m);
          call->contact = m.id;
          strlcpy(call->name, m.name, sizeof(call->name));
        }
      else
        {
          strlcpy(call->name, e->name, sizeof(call->name));
        }
    }

  pnut_contacts_calls_reply(&c->server, req, PNUT_STATUS_OK, out);
}

/****************************************************************************
 * Name: ct_start
 *
 * Description:
 *   The current job: answered from memory, or planned and given to a
 *   worker.
 *
 ****************************************************************************/

static void ct_start(FAR struct contacts_s *c)
{
  FAR struct contacts_job_s *job = &c->current;
  pnut_contacts_call_t call;
  pnut_contacts_match_t m;
  int ret = OK;

  switch (job->kind)
    {
      case CONTACTS_LIST:
        cstore_list(&c->store, &job->in.list, &c->answer.page);
        pnut_contacts_list_reply(&c->server, &job->req, PNUT_STATUS_OK,
                                 &c->answer.page);
        return;

      case CONTACTS_MATCH:
        if (job->in.match.has_node)
          {
            ret = job->in.match.number[0] != '\0' ? -EINVAL :
                  cstore_plan_node(&c->store, &job->in.match.node,
                                   &c->work.node);
            if (ret > 0)
              {
                ct_submit(c, CONTACTS_WORK_NODE, ct_node_run,
                          &c->work.node);
              }
            else if (ret == 0)
              {
                pnut_contacts_match_reply(&c->server, &job->req,
                                          PNUT_STATUS_OK,
                                          &c->work.node.match);
              }
            break;
          }

        cstore_match(&c->store, job->in.match.number, &c->answer.match);
        pnut_contacts_match_reply(&c->server, &job->req, PNUT_STATUS_OK,
                                  &c->answer.match);
        return;

      case CONTACTS_CALLS:
        ct_calls(c, &job->req, &job->in.calls);
        return;

      case CONTACTS_MATCH_PART:

        /* A number not the default read from its file, on a worker */

        if (cstore_plan_part(&c->store, &job->in.part, &c->work.part) > 0)
          {
            ct_submit(c, CONTACTS_WORK_PART, ct_part_run, &c->work.part);
            return;
          }

        pnut_contacts_match_part_reply(&c->server, &job->req,
                                       PNUT_STATUS_OK, &c->work.part.page);
        return;

      case CONTACTS_GET:
        ret = cstore_plan_get(&c->store, job->in.get.id, &c->work.get);
        if (ret == OK)
          {
            ct_submit(c, CONTACTS_WORK_GET, ct_get_run, &c->work.get);
          }
        break;

      case CONTACTS_PUT:
        ret = cstore_plan_put(&c->store, &job->in.put, ct_now_ms(),
                              &c->work.put);
        if (ret == OK)
          {
            ct_submit(c, CONTACTS_WORK_PUT, ct_put_run, &c->work.put);
          }
        break;

      case CONTACTS_DELETE:
        ret = cstore_plan_delete(&c->store, job->in.del.id, &c->work.del);
        if (ret == OK)
          {
            ct_submit(c, CONTACTS_WORK_DELETE, ct_delete_run,
                      &c->work.del);
          }
        break;

      case CONTACTS_FORGET:
        if (job->in.forget.all)
          {
            ccalls_plan_clear(&c->calls, true, ct_cutoff(c),
                              &c->work.clear);
            ct_submit(c, CONTACTS_WORK_CLEAR, ct_clear_run,
                      &c->work.clear);
            break;
          }

        ret = ccalls_plan_forget(&c->calls, job->in.forget.call,
                                 &c->work.add);
        if (ret == OK)
          {
            ct_submit(c, CONTACTS_WORK_ADD, ct_add_run, &c->work.add);
          }
        break;

      case CONTACTS_CALL:

        /* The contact the number is now, kept with the call */

        call = job->in.call;
        cstore_match(&c->store, call.number, &m);
        call.contact = m.id;
        ret = ccalls_plan_call(&c->calls, &call, ct_cutoff(c),
                               &c->work.add);
        if (ret == OK)
          {
            ct_submit(c, CONTACTS_WORK_ADD, ct_add_run, &c->work.add);
          }
        break;

      case CONTACTS_EXPIRE:
        ccalls_plan_clear(&c->calls, false, ct_cutoff(c), &c->work.clear);
        ct_submit(c, CONTACTS_WORK_CLEAR, ct_clear_run, &c->work.clear);
        break;

      default:
        break;
    }

  if (ret < 0)
    {
      pnut_log(&c->module, PNUT_LOG_DEBUG, "A job of kind %d refused: %d",
               (int)job->kind, ret);
      if (job->answer)
        {
          ct_status(c, &job->req, ret);
        }
    }
}

/****************************************************************************
 * Name: ct_next
 *
 * Description:
 *   The next job, once the store is read and no worker has one.
 *
 ****************************************************************************/

static void ct_next(FAR struct contacts_s *c)
{
  while (!c->working && c->loaded && !c->stopped && c->count > 0)
    {
      c->current = c->queue[c->head];
      c->head = (uint8_t)((c->head + 1) % CONTACTS_QUEUE);
      c->count--;
      if (c->failed)
        {
          if (c->current.answer)
            {
              ct_fail(c, &c->current.req, PNUT_STATUS_INTERNAL,
                      CT_CODE(STORE), "the store cannot be read");
            }
          else if (c->current.kind == CONTACTS_CALL)
            {
              pnut_log(&c->module, PNUT_LOG_ERROR,
                       "A call not kept: the store cannot be read");
            }

          continue;
        }

      ct_start(c);
    }
}

/****************************************************************************
 * Name: ct_allowed
 *
 * Description:
 *   A caller's request, once allowed: queued behind the jobs before it.
 *
 ****************************************************************************/

static void ct_allowed(FAR struct contacts_s *c,
                       FAR const struct pnut_request_s *req, uint8_t kind,
                       FAR const void *in, size_t size)
{
  FAR struct contacts_job_s *job;

  job = ct_slot(c, false);
  if (job == NULL)
    {
      ct_fail(c, req, PNUT_STATUS_BUSY, CT_CODE(NONE),
              "too many requests wait");
      return;
    }

  job->kind   = kind;
  job->answer = true;
  job->req    = *req;
  memcpy(&job->in, in, size);
  ct_next(c);
}

/****************************************************************************
 * Name: ct_who
 ****************************************************************************/

static void ct_who(FAR struct pnut_services_client_s *client, int status,
                   FAR const pnut_services_who_reply_t *out,
                   FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_ask_s *ask = arg;
  FAR struct contacts_s *c = ask->contacts;
  char denied[64];
  bool unknown;

  ask->used = false;
  if (c->stopped)
    {
      return;
    }

  if (status == PNUT_STATUS_OK && out != NULL && out->permitted)
    {
      ct_allowed(c, &ask->job.req, ask->job.kind, &ask->job.in,
                 sizeof(ask->job.in));
      return;
    }

  unknown = status == PNUT_STATUS_UNAVAILABLE ||
            status == PNUT_STATUS_TIMEOUT;
  snprintf(denied, sizeof(denied), "without the permission %s",
           contacts_permission(ask->job.kind));
  pnut_log(&c->module, PNUT_LOG_DEBUG, "A request of kind %d refused",
           (int)ask->job.kind);
  ct_fail(c, &ask->job.req, unknown ? PNUT_STATUS_UNAVAILABLE :
          PNUT_STATUS_DENIED, CT_CODE(DENIED), unknown ?
          "who calls cannot be told now" : denied);
}

/****************************************************************************
 * Name: ct_ask
 *
 * Description:
 *   Ask Service states whether the program that sent a request has the
 *   permission it needs, keeping it meanwhile.  Without Service states
 *   configured (tests), every caller is let in.
 *
 ****************************************************************************/

static void ct_ask(FAR struct contacts_s *c,
                   FAR const struct pnut_request_s *req, uint8_t kind,
                   FAR const void *in, size_t size)
{
  FAR struct contacts_ask_s *ask = NULL;
  pnut_services_who_request_t who;
  int i;
  int ret;

  if (c->config.services == NULL)
    {
      ct_allowed(c, req, kind, in, size);
      return;
    }

  for (i = 0; i < CONTACTS_ASKS; i++)
    {
      if (!c->asks[i].used)
        {
          ask = &c->asks[i];
          break;
        }
    }

  if (ask == NULL)
    {
      ct_fail(c, req, PNUT_STATUS_BUSY, CT_CODE(NONE),
              "too many requests wait");
      return;
    }

  memset(&ask->job, 0, sizeof(ask->job));
  ask->contacts = c;
  ask->job.kind = kind;
  ask->job.req  = *req;
  memcpy(&ask->job.in, in, size);

  memset(&who, 0, sizeof(who));
  who.pid = req->pid;
  strlcpy(who.permission, contacts_permission(kind),
          sizeof(who.permission));
  ret = c->services_open ?
        pnut_services_who(&c->services, &who, 0, ct_who, ask) : -ENOTCONN;
  if (ret < 0)
    {
      ct_fail(c, req, PNUT_STATUS_UNAVAILABLE, CT_CODE(DENIED),
              "who calls cannot be told now");
      return;
    }

  ask->used = true;
}

/****************************************************************************
 * Name: ct_list, ct_get, ct_put, ct_delete, ct_match, ct_calls_in,
 *       ct_forget, ct_match_part
 ****************************************************************************/

static void ct_list(FAR struct pnut_contacts_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_contacts_list_request_t *in,
                    FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_LIST, in, sizeof(*in));
}

static void ct_get(FAR struct pnut_contacts_server_s *server,
                   FAR const struct pnut_request_s *req,
                   FAR const pnut_contacts_get_request_t *in, FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_GET, in, sizeof(*in));
}

static void ct_put(FAR struct pnut_contacts_server_s *server,
                   FAR const struct pnut_request_s *req,
                   FAR const pnut_contacts_contact_t *in, FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_PUT, in, sizeof(*in));
}

static void ct_delete(FAR struct pnut_contacts_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_contacts_delete_request_t *in,
                      FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_DELETE, in, sizeof(*in));
}

static void ct_match(FAR struct pnut_contacts_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_contacts_match_request_t *in,
                     FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_MATCH, in, sizeof(*in));
}

static void ct_calls_in(FAR struct pnut_contacts_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_contacts_calls_request_t *in,
                        FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_CALLS, in, sizeof(*in));
}

static void ct_forget(FAR struct pnut_contacts_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_contacts_forget_request_t *in,
                      FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_FORGET, in, sizeof(*in));
}

static void ct_match_part(FAR struct pnut_contacts_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_contacts_match_part_request_t *in,
                          FAR void *arg)
{
  ct_ask(arg, req, CONTACTS_MATCH_PART, in, sizeof(*in));
}

static const struct pnut_contacts_handlers_s g_ct_handlers =
{
  .list        = ct_list,
  .get         = ct_get,
  .put         = ct_put,
  .delete      = ct_delete,
  .match       = ct_match,
  .calls       = ct_calls_in,
  .forget_call = ct_forget,
  .match_part  = ct_match_part,
};

/****************************************************************************
 * Name: ct_time
 *
 * Description:
 *   Time's topic: once the clock is set, calls older than 90 days go.
 *
 ****************************************************************************/

static void ct_time(FAR struct pnut_time_change_reader_s *reader,
                    FAR const pnut_time_change_t *msg, FAR void *arg)
{
  FAR struct contacts_s *c = arg;
  bool was = c->clock_set;

  c->clock_set = msg->source != PNUT_TIME_INFO_SOURCE_NONE;
  if (c->clock_set && (!was || msg->step != 0) && c->loaded &&
      !c->failed && ct_own(c, CONTACTS_EXPIRE, NULL) == OK)
    {
      ct_next(c);
    }
}

/****************************************************************************
 * Name: ct_cleanup
 ****************************************************************************/

static void ct_cleanup(FAR struct contacts_s *c)
{
  if (c->retry != NULL)
    {
      pnut_timer_cancel(c->module.loop, c->retry);
      c->retry = NULL;
    }

  if (c->services_open)
    {
      pnut_services_disconnect(&c->services);
      c->services_open = false;
    }

  if (c->serving)
    {
      pnut_contacts_close(&c->server);
      c->serving = false;
    }

  if (c->timing)
    {
      pnut_time_change_unsubscribe(&c->time);
      c->timing = false;
    }

  pnut_topic_unadvertise(c->changes);
  c->changes = NULL;
}

/****************************************************************************
 * Name: ct_start_module
 ****************************************************************************/

static int ct_start_module(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop)
{
  FAR struct contacts_s *c = (FAR struct contacts_s *)module;
  int ret;

  ret = pnut_contacts_change_advertise(loop, &c->changes);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING, "No contacts topic: %d", ret);
      c->changes = NULL;
    }

  ret = pnut_time_change_subscribe(loop, ct_time, c, &c->time);
  c->timing = ret >= 0;
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING, "No time topic: %d", ret);
    }

  ret = pnut_contacts_serve(loop, CONTACTS_SERVICE, 0, &g_ct_handlers, c,
                            &c->server);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot serve: %d", ret);
      ct_cleanup(c);
      return ret;
    }

  c->serving = true;
  if (c->config.services != NULL)
    {
      ret = pnut_services_connect(loop, c->config.services, NULL, NULL,
                                  &c->services);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING,
                   "No Service states: %d; callers refused", ret);
        }
      else
        {
          c->services_open = true;
        }
    }

  /* The store's files, read on a worker; the module is ready once they
   * are, and requests wait meanwhile
   */

  ret = ct_load(c);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot read the store: %d", ret);
      ct_cleanup(c);
      return ret;
    }

  return OK;
}

/****************************************************************************
 * Name: ct_stop
 ****************************************************************************/

static void ct_stop(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct contacts_s *c = (FAR struct contacts_s *)module;

  c->stopped = true;
  ct_cleanup(c);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void contacts_init(FAR struct contacts_s *c,
                   FAR const struct contacts_config_s *config)
{
  memset(c, 0, sizeof(*c));
  c->config       = *config;
  c->module.name  = "contacts";
  c->module.start = ct_start_module;
  c->module.stop  = ct_stop;
  cstore_init(&c->store, config->dir, config->country,
              config->max != 0 ? config->max : CONTACTS_MAX);
  ccalls_init(&c->calls, config->dir,
              config->calls != 0 ? config->calls : CCALLS_MAX);
}

void contacts_deinit(FAR struct contacts_s *c)
{
  ct_work_free(c);
  cstore_free(&c->store);
  ccalls_free(&c->calls);
}

int contacts_call(FAR struct contacts_s *c,
                  FAR const pnut_contacts_call_t *call)
{
  int ret;

  if (c->stopped)
    {
      return -ESHUTDOWN;
    }

  ret = ct_own(c, CONTACTS_CALL, call);
  if (ret < 0)
    {
      pnut_log(&c->module, PNUT_LOG_ERROR, "A call not kept: %d", ret);
      return ret;
    }

  ct_next(c);
  return OK;
}

FAR const char *contacts_permission(uint8_t kind)
{
  switch (kind)
    {
      case CONTACTS_LIST:
        return PNUT_CONTACTS_LIST_PERMISSION;

      case CONTACTS_GET:
        return PNUT_CONTACTS_GET_PERMISSION;

      case CONTACTS_MATCH:
        return PNUT_CONTACTS_MATCH_PERMISSION;

      case CONTACTS_MATCH_PART:
        return PNUT_CONTACTS_MATCH_PART_PERMISSION;

      case CONTACTS_CALLS:
        return PNUT_CONTACTS_CALLS_PERMISSION;

      case CONTACTS_DELETE:
        return PNUT_CONTACTS_DELETE_PERMISSION;

      case CONTACTS_FORGET:
        return PNUT_CONTACTS_FORGET_CALL_PERMISSION;

      case CONTACTS_PUT:
      default:                    /* Contacts' own, never a caller's */
        return PNUT_CONTACTS_PUT_PERMISSION;
    }
}
