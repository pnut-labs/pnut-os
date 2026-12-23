/****************************************************************************
 * pnut-os/src/lib/include/pnut/fetch.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_FETCH_H
#define __PNUT_OS_LIB_PNUT_FETCH_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/http.h>
#include <pnut/loop.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PNUT_FETCH_HOSTS     8     /* Hosts a fetch may reach, at most: a
                                    * manifest's (pnut/manifest.proto) */
#define PNUT_FETCH_HOST_MAX  64    /* A host as a manifest names it, with
                                    * its NUL */
#define PNUT_FETCH_AGENT_MAX 64    /* A User-Agent, with its NUL */
#define PNUT_FETCH_HEADERS_MAX 256 /* A request's own headers, each with
                                    * its CR LF, and a NUL */
#define PNUT_FETCH_PATH_MAX  128   /* A file's path, with its NUL and the
                                    * ".new" of the file written beside
                                    * it */

/* The least stack the loop's workers need for a fetch, in bytes
 * (pnut_loop_config_s's stacksize): a name's lookup and the socket's
 * calls under it, as the Radio app's worker has for the same client; or
 * the file system's writes; or the app's piece handler and all it calls,
 * a JSON reader and its callbacks say.  One at a time, never two.  Not
 * yet measured on the phone.
 */

#define PNUT_FETCH_STACK     8192

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A request's method: GET, the only one the HTTP client has yet */

enum pnut_fetch_method_e
{
  PNUT_FETCH_GET = 0
};

/* The body in pieces, as it comes (RFC 0023): called on the worker, not
 * on the loop, with the fetch's lock held, for each piece of up to 512
 * bytes, in order, the cap counted over them all; then once more, data
 * NULL and len 0, when the body has ended whole (not one that is empty,
 * or known to be cut short: the done callback alone tells of those).  It
 * reads the piece (a JSON reader, say) into memory of the app's that only
 * it touches until the done callback, and returns at once: it calls no
 * function of the loop's or the fetch's, and the loop waits for a call
 * under way, in pnut_fetch_cancel() and before the deadline's answer.
 * None comes once pnut_fetch_cancel() has returned or the deadline has
 * passed, nor after the done callback.  It returns zero, or a
 * negated errno value that ends the fetch, the done callback's answer.
 *
 * With a path it is also the app's check of what goes into the file: a
 * piece it refuses is not written, and the new file is renamed over the
 * old one only after the last call returned zero.  A server's 200 does
 * not say that the body is the app's: a Wi-Fi network's login page comes
 * with one, and a body with neither a length nor chunks may be half a
 * reply (pnut_fetch_answer_s).  So it refuses as soon as it can what
 * cannot be the app's content, at the first byte say (a piece may be no
 * longer, the first one too), and at the last call what is not all
 * there: a reader's document not ended, a value the app needs not seen.
 * Zero from the last call is not yet a file replaced, whose flush may
 * fail or end past the deadline: only the done callback's OK is.
 */

typedef CODE int (*pnut_fetch_piece_t)(FAR const uint8_t *data, size_t len,
                                       FAR void *arg);

/* What to fetch (RFC 0023), for a native app: shaped like the HTTP
 * requests Network carries for every app (RFC 0015), a method, a URL,
 * headers, the body into memory, into a file or in pieces, so that
 * WebAssembly apps get the same calls through Network later.  Everything
 * is copied: none of it need outlive pnut_fetch_start().
 */

struct pnut_fetch_request_s
{
  uint8_t method;                 /* PNUT_FETCH_GET */
  FAR const char *url;            /* http:// (pnut/http.h), up to
                                   * PNUT_HTTP_URL_MAX with its NUL */
  FAR const char *agent;          /* User-Agent, or NULL for none; up to
                                   * PNUT_FETCH_AGENT_MAX with its NUL,
                                   * no control character */

  /* The hosts the app's manifest names (RFC 0015): the URL's host and
   * every redirect's must be one of them (pnut_http_host_allowed()), or
   * the fetch fails with -EPERM before anything is sent there
   */

  FAR const char *const *hosts;
  size_t nhosts;                  /* PNUT_FETCH_HOSTS at most */

  /* The owner's answer to the app's Internet permission, as the system
   * UI's Ask gave it (pnut/ui.proto, RFC 0015): until it is true, the
   * fetch is refused with -EACCES, before anything else is looked at.
   * Asked before the app's first request, and never by the app's own
   * prompt: an app takes it from appperm_allowed(), which asks and keeps
   * the answer (src/apps/common/appperm.h).  For a native app this guards
   * against a mistake (a request before the owner was asked), not against
   * intent (RFC 0002).
   */

  bool allowed;

  uint32_t deadline_ms;           /* The whole fetch's, from its start,
                                   * queued time included; not zero.  The
                                   * worker keeps to it too, each wait
                                   * no longer than the time left */
  size_t max_size;                /* The body's bytes, at most; not zero:
                                   * a larger body fails with -EFBIG */

  /* NULL: the body into memory, handed to the done callback.  Otherwise
   * the file it goes into, written beside it as <path>.new and renamed
   * over it once whole (RFC 0011), its folders made: a failed fetch
   * never leaves half a file, nor replaces the last good one.  Whether
   * the content is the app's own is for piece, below, to say.  One fetch
   * into a path at a time: two would write the same <path>.new.
   */

  FAR const char *path;

  /* More of the request's headers, each "Name: value", nheaders of them,
   * or NULL: up to PNUT_FETCH_HEADERS_MAX bytes in all with a CR LF
   * after each.  A name is a token (RFC 9110), a value has no control
   * character but a tab.  Not one the client sets, nor one that changes
   * how the body comes: Host, User-Agent (agent, above), Connection,
   * Content-Length, Transfer-Encoding, TE, Accept-Encoding, Upgrade.
   *
   * They go only to the URL's own host and port, so that a key in one
   * is not another server's to read: a redirect to another host, one of
   * hosts too ("api.example.com" to "cdn.example.com"), or to another
   * port is followed without them, and so is every one after it, one
   * back to the URL's host included.
   */

  FAR const char *const *headers;
  size_t nheaders;

  /* Or NULL: the body in pieces as it comes, to this; the done callback
   * follows the last.  With path NULL it is neither kept nor written;
   * with a path it goes into the file too, and this may refuse it before
   * the last good file is replaced (pnut_fetch_piece_t).
   */

  pnut_fetch_piece_t piece;
};

/* A fetch's answer, for the done callback's time only */

struct pnut_fetch_answer_s
{
  /* Zero (OK): a 2xx status and its whole body, never an empty one; or a
   * negated errno value (pnut_fetch_start()).  Whole as far as can be
   * told: a body with neither a Content-Length nor chunks ends where the
   * server closes, and one the server cut short there looks the same.
   */

  int ret;
  int status;                     /* The last response's HTTP status; 0
                                   * for none, or none since a redirect */
  int redirects;                  /* Redirects followed, one to a host
                                   * then refused among them */
  FAR const char *type;           /* Content-Type, or "" */
  FAR const uint8_t *body;        /* Into memory: the body, a NUL after
                                   * it; NULL for a file or pieces */
  size_t len;                     /* The body's bytes, kept, written or
                                   * handed over in pieces */
};

struct pnut_fetch_s;

/* Called on the loop, once, unless the fetch was cancelled */

typedef CODE void
  (*pnut_fetch_done_t)(FAR struct pnut_loop_s *loop,
                       FAR const struct pnut_fetch_answer_s *answer,
                       FAR void *arg);

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: pnut_fetch_start
 *
 * Description:
 *   Fetch a URL on one of the loop's workers, never on the loop, and
 *   answer on the loop (RFC 0023).  The fetch holds its own copy of the
 *   request and its own memory, about 4.6 KB of heap, until its worker is
 *   done with it.  Once the headers have come, the worker takes the
 *   body's memory too: for one into memory, its Content-Length, or the
 *   cap when none is given (one byte more for a NUL); for one into a
 *   file or in pieces, 512 bytes.
 *
 *   A fetch takes one of the loop's timers until it is answered, and one
 *   of its jobs until its worker is done: a fetch started again from the
 *   done callback of one answered at its deadline needs a timer and a job
 *   more, the first timer given back only once that callback returns, the
 *   job once the worker has stopped.
 *
 *   The deadline counts from now.  When it passes, the done callback is
 *   called at once with -ETIMEDOUT, without waiting for the worker (but
 *   for a call of the piece handler under way), and the fetch stops at
 *   the worker's next step: it connects to nothing more, reads no more,
 *   renames nothing over the last good file, and its late answer is
 *   dropped.  A name lookup under way cannot be interrupted (NuttX's
 *   gives up after its own timeouts): the fetch stops once it returns,
 *   and until then holds the worker, and the loop's other jobs wait (RFC
 *   0023, Costs and risks).
 *
 *   It logs nothing: its URL may carry a position or a search's words,
 *   which the caller logs, at debug only (RFC 0026).
 *
 *   A fetch still queued or under way when the loop is destroyed is
 *   freed then, its done callback not called: pnut_loop_destroy() waits
 *   for the worker, at most until the deadline or a lookup's end, or less
 *   once the fetch is cancelled.  Until it returns, the piece handler of
 *   a fetch not cancelled may still be called: the app cancels the fetch
 *   first, or keeps what arg points to until then.
 *
 * Input Parameters:
 *   loop   - The loop, with a worker of PNUT_FETCH_STACK bytes of stack
 *            at least.
 *   req    - What to fetch, copied.
 *   done   - Called on the loop with the answer, unless cancelled first.
 *   arg    - Passed to done, and to the piece handler.
 *   fetchp - Where to return the fetch, for pnut_fetch_cancel(), or
 *            NULL.  It is the caller's until done returns or the fetch
 *            is cancelled, never after.
 *
 * Returned Value:
 *   Zero (OK): done will be called, unless the fetch is cancelled.
 *   Otherwise a negated errno value, and done is never called:
 *     -EACCES           the owner has not allowed the app the internet
 *                       (allowed false): asked not yet, or refused
 *     -EINVAL           no loop, request, done or URL, another method, no
 *                       deadline or no cap, a loop whose workers' stacks
 *                       are smaller than PNUT_FETCH_STACK, a header
 *                       refused or too long, more than PNUT_FETCH_HOSTS
 *                       hosts, a host longer than PNUT_FETCH_HOST_MAX, a
 *                       User-Agent longer than PNUT_FETCH_AGENT_MAX or
 *                       with a control character, or a path that ends in
 *                       "/"
 *     -EPROTONOSUPPORT, -EINVAL, -ENAMETOOLONG  the URL, as
 *                       pnut_http_parse_url(); -ENAMETOOLONG too for a
 *                       path, or its name with ".new", too long
 *     -EPERM            the URL's host is not one of the hosts
 *     -EBUSY            the loop's jobs or timers are all taken
 *     -ENOSYS           the loop has no worker
 *     -ENOMEM, or eventfd()'s error
 *   The done callback's answer is zero, or:
 *     -ETIMEDOUT        the deadline passed
 *     -EFBIG            the body is larger than the cap
 *     -ENOMEM           no memory for the body
 *     -EBADMSG          a status other than 2xx (answer->status): its body
 *                       is not kept, nor written
 *     -ENODATA          a 2xx status, a 204 among them, with an empty
 *                       body: never taken as an answer
 *     -EIO              the body cut short: fewer bytes than its
 *                       Content-Length, or chunks without the last
 *     -EPERM            a redirect to a host that is not one of the hosts
 *     -EPROTONOSUPPORT, -EINVAL  a redirect to https://, or to a URL of
 *                       another kind
 *     -ENAMETOOLONG     the request longer than PNUT_HTTP_BUFFER: a long
 *                       URL with long headers, or with many spaces and
 *                       bytes outside ASCII, sent as three bytes each; or
 *                       a redirect's URL too long
 *     pnut_http_get()'s and pnut_http_read()'s other errors, the file's
 *     (-ENOSPC, ...), or the piece handler's
 *
 ****************************************************************************/

int pnut_fetch_start(FAR struct pnut_loop_s *loop,
                     FAR const struct pnut_fetch_request_s *req,
                     pnut_fetch_done_t done, FAR void *arg,
                     FAR struct pnut_fetch_s **fetchp);

/****************************************************************************
 * Name: pnut_fetch_cancel
 *
 * Description:
 *   Cancel a fetch, on the loop: it returns at once, without waiting for
 *   the worker (but for a call of the piece handler under way), and the
 *   done callback is not called.  The fetch stops at the worker's next
 *   step, as at its deadline.  It may be called from the fetch's own done
 *   callback, where it does nothing, as with NULL.  A fetch cancelled as
 *   its body ends, in the piece handler's last call or after it, may still
 *   replace the file.
 *
 ****************************************************************************/

void pnut_fetch_cancel(FAR struct pnut_fetch_s *fetch);

#endif /* __PNUT_OS_LIB_PNUT_FETCH_H */
