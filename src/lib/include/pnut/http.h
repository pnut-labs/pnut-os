/****************************************************************************
 * pnut-os/src/lib/include/pnut/http.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_HTTP_H
#define __PNUT_OS_LIB_PNUT_HTTP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/socket.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PNUT_HTTP_URL_MAX     768   /* A URL, with its NUL (RFC 0023): a
                                     * forecast's request, which names
                                     * each field it wants, is 579 */
#define PNUT_HTTP_HOST_MAX    128   /* A host's name, with its NUL */
#define PNUT_HTTP_TYPE_MAX    64    /* Content-Type, cut short */
#define PNUT_HTTP_NAME_MAX    64    /* icy-name, cut short */
#define PNUT_HTTP_BUFFER      1024  /* Bytes read ahead */
#define PNUT_HTTP_REDIRECTS   3     /* Redirects followed, at most */
#define PNUT_HTTP_HEADERS     16384 /* A response's headers, at most, and
                                     * a chunked body's trailer */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* An http:// URL, taken apart */

struct pnut_http_url_s
{
  char host[PNUT_HTTP_HOST_MAX];  /* A name or an address; an IPv6 address
                                   * without its brackets */
  uint16_t port;                  /* 80 unless the URL names one */
  FAR const char *path;           /* Into the URL: from its "/", or "" for
                                   * none ("/" is sent) */
};

/* A client of plain HTTP (HTTP/1.0 and 1.1, and ICY, SHOUTcast's), for a
 * worker thread or a thread of its own: each call blocks, for the
 * timeouts given at most, and none may run on an event loop.  It GETs one
 * URL at a time, following redirects, and reads the body as it comes:
 * with a length, chunked, or until the server closes.  It logs nothing:
 * its caller has what it needs to.
 *
 * It connects to public addresses only (pnut_http_public()), unless its
 * caller sets local after pnut_http_init().  Then the URL the caller
 * gives may be at a local address, and a redirect may lead to one only
 * from a server at a local address: a public server's redirect to a
 * local address is refused.  A host, the URL's or a redirect's, with no
 * address it may connect to fails with -EACCES.  A URL from the network,
 * a directory's station or its redirect, could name the owner's router
 * or the phone itself: anyone can add a station to a directory.  A URL
 * the owner types may be local, and so may a local server's redirect.
 *
 * It may be kept to a list of hosts, an app's manifest's (RFC 0015): set
 * hosts and nhosts after pnut_http_init(), and a URL or a redirect to any
 * other host fails with -EPERM before its name is looked up.
 *
 * It may send headers of its caller's own, an API's key say: set headers
 * after pnut_http_init().  They go only to the origin of the URL the
 * caller gives, its host (compared without regard to case) and its port.
 * A redirect to another host, one in hosts too, or to another port is
 * followed without them, and so is every redirect after it, one back to
 * the first origin included.  The User-Agent is sent to all.
 *
 * It may be given a deadline (pnut_http_deadline()): every wait then ends
 * by it, each address's connect, each byte, each redirect's, and a call
 * that finds it passed fails with -ETIMEDOUT.  A name's lookup cannot be
 * cut short: it is checked once the lookup returns.
 *
 * The caller allocates it (about 3.5 KB: on the heap) and keeps it from
 * pnut_http_init() to pnut_http_deinit(); the fields below the comment
 * "The response" are the last response's, to read after pnut_http_get().
 */

struct pnut_http_s
{
  FAR const char *agent;          /* User-Agent, the caller's */
  FAR const char *headers;        /* More of the request's headers, the
                                   * caller's, each "Name: value\r\n";
                                   * NULL for none.  The caller checks
                                   * them: they are sent as they are, to
                                   * the URL's host and port alone, never
                                   * to a redirect's other one */
  int connect_ms;                 /* Waiting to connect, per address */
  int read_ms;                    /* Waiting for each byte, at most */
  bool local;                     /* A local address too: the URL's,
                                   * a local server's redirect's; false
                                   * unless the caller sets it */
  FAR const char *const *hosts;   /* The hosts it may reach, kept by the
                                   * caller (pnut_http_host_allowed());
                                   * NULL for any */
  size_t nhosts;
  uint64_t end;                   /* When every wait ends, whatever its
                                   * own time: CLOCK_MONOTONIC, in ms
                                   * (pnut_http_deadline()); 0 for none */
  int fd;                         /* The connection; -1 for none */
  int wake;                       /* An eventfd: pnut_http_cancel() */
  volatile bool cancelled;

  /* The response */

  int status;                     /* 200, 404, ... */
  bool icy;                       /* "ICY 200 OK", not "HTTP/1.x" */
  bool chunked;                   /* Transfer-Encoding: chunked */
  int64_t length;                 /* Content-Length; -1 when not given */
  int bitrate;                    /* icy-br, kbps; 0 when not given */
  int redirects;                  /* Redirects followed to get here */
  char type[PNUT_HTTP_TYPE_MAX];  /* Content-Type, or "" */
  char name[PNUT_HTTP_NAME_MAX];  /* icy-name, or "" */
  char url[PNUT_HTTP_URL_MAX];    /* The URL answered, after redirects */

  /* The body's reading, the library's */

  int64_t left;                   /* Of the body, of the chunk, or of
                                   * what the trailer may take */
  uint8_t state;
  uint16_t pos;
  uint16_t len;
  char location[PNUT_HTTP_URL_MAX];
  char line[PNUT_HTTP_URL_MAX + 32];
  char buf[PNUT_HTTP_BUFFER];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: pnut_http_init
 *
 * Description:
 *   Make a client.
 *
 * Input Parameters:
 *   http       - The client, the caller's.
 *   agent      - Its User-Agent, kept by the caller; nothing else about the
 *                device or its owner is sent.
 *   connect_ms - The time to connect to each of the host's addresses.
 *   read_ms    - The time to wait for the server to take or give a byte.
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value: its eventfd could not be made.
 *
 ****************************************************************************/

int pnut_http_init(FAR struct pnut_http_s *http, FAR const char *agent,
                   int connect_ms, int read_ms);

/* Close its connection, and free what it holds */

void pnut_http_deinit(FAR struct pnut_http_s *http);

/****************************************************************************
 * Name: pnut_http_get
 *
 * Description:
 *   GET a URL, closing the connection before: look its host up
 *   (getaddrinfo(), which no cancel interrupts: NuttX's lookup gives up
 *   after its own timeouts), connect to one of its public addresses (any
 *   of its addresses with http->local), send the request and read the
 *   response's status and headers, following up to PNUT_HTTP_REDIRECTS
 *   redirects (301, 302, 303, 307, 308 to http://, absolute or relative),
 *   each host's addresses checked as the URL's; a redirect's local only
 *   with http->local and from a server at a local address.  With
 *   http->hosts, the URL's host and each redirect's must be one of them.
 *   http->headers are sent until a redirect leaves the URL's host and
 *   port, and not after.
 *   The body is read with pnut_http_read() next.
 *
 * Returned Value:
 *   Zero (OK) with a response, whatever its status (http->status);
 *   otherwise a negated errno value:
 *     -EPROTONOSUPPORT  the URL, or a redirect, is https://
 *     -EINVAL           not an http:// URL
 *     -ENAMETOOLONG     a URL, its host or the request too long
 *     -ENXIO            the host's name has no address
 *     -EACCES           the host has no public address, and http->local
 *                       is not set or the host is a redirect's from a
 *                       public server: nothing was sent to it
 *     -EPERM            the host, the URL's or a redirect's, is not in
 *                       http->hosts: it was not looked up
 *     -ETIMEDOUT        no connection, or no byte, in time
 *     -ECANCELED        pnut_http_cancel() was called
 *     -EPROTO           the answer is not HTTP, or its headers too long
 *     -EIO              the connection ended before the headers did
 *     -ELOOP            more redirects than PNUT_HTTP_REDIRECTS
 *   or the socket's own error (-ECONNREFUSED, -ENETUNREACH, ...).
 *
 ****************************************************************************/

int pnut_http_get(FAR struct pnut_http_s *http, FAR const char *url);

/****************************************************************************
 * Name: pnut_http_read
 *
 * Description:
 *   Read the body of the response pnut_http_get() got: up to len bytes,
 *   as soon as some have come.
 *
 * Returned Value:
 *   The bytes read; 0 at the body's end (its length, its last chunk, or
 *   the server closing, for a body of neither: whole or cut short there,
 *   it cannot tell); or a negated errno value, as pnut_http_get()'s: -EIO
 *   when the connection ends before its length or its last chunk, -EPROTO
 *   when a chunk's size is not one, or the lines after the last chunk (the
 *   trailer, read and dropped) are longer than PNUT_HTTP_HEADERS in all.
 *
 ****************************************************************************/

ssize_t pnut_http_read(FAR struct pnut_http_s *http, FAR void *buf,
                       size_t len);

/****************************************************************************
 * Name: pnut_http_deadline
 *
 * Description:
 *   Set when the client's calls end, ms from now: each wait no longer than
 *   the time left, whatever connect_ms and read_ms say, and -ETIMEDOUT
 *   once it has passed, until another deadline is set; 0 for none.  Call
 *   it from the client's thread, or before handing the client to it.
 *
 ****************************************************************************/

void pnut_http_deadline(FAR struct pnut_http_s *http, uint32_t ms);

/****************************************************************************
 * Name: pnut_http_cancel
 *
 * Description:
 *   Cancel what the client does, from any thread, between pnut_http_init()
 *   and pnut_http_deinit(): a wait for a connection or a byte returns
 *   -ECANCELED at once, and so does every later call.  It wakes the waiter
 *   through the client's eventfd, which every wait polls with the socket:
 *   closing a socket another thread waits on wakes no one on NuttX, whose
 *   files stay open while a call uses them.
 *
 ****************************************************************************/

void pnut_http_cancel(FAR struct pnut_http_s *http);

/****************************************************************************
 * Name: pnut_http_parse_url
 *
 * Description:
 *   Take an http:// URL apart: "http://host[:port][/path]", the host a
 *   name, an IPv4 address or an IPv6 one in brackets.
 *
 * Returned Value:
 *   Zero (OK), or -EPROTONOSUPPORT (https://), -EINVAL or -ENAMETOOLONG,
 *   as pnut_http_get().
 *
 ****************************************************************************/

int pnut_http_parse_url(FAR const char *url,
                        FAR struct pnut_http_url_s *parts);

/****************************************************************************
 * Name: pnut_http_public
 *
 * Description:
 *   Whether an address is public: one a server on the Internet can have.
 *   The phone's own, a local network's and those no server has are not:
 *     IPv4  0/8, 10/8, 100.64/10 (an operator's NAT), 127/8, 169.254/16,
 *           172.16/12, 192.0.0/24, 192.168/16, 198.18/15, 224/4 and 240/4
 *           (255.255.255.255 with it)
 *     IPv6  one that carries an IPv4 address is judged as that address:
 *           mapped (::ffff:0:0/96), translated (::ffff:0:0:0/96) or
 *           NAT64's (64:ff9b::/96), in the last 4 bytes; 6to4's
 *           (2002::/16), in bytes 2 to 5.  Any other is public only in
 *           2000::/3, global unicast, and there not Teredo's 2001::/32
 *           nor documentation's 2001:db8::/32; so not ::/96 (::, ::1),
 *           64:ff9b:1::/48 (a local NAT64's), fc00::/7, fe80::/10,
 *           fec0::/10, ff00::/8 nor any other outside 2000::/3
 *   Another family is not public.  pnut_http_get() asks it of each
 *   address it connects to.
 *
 * Input Parameters:
 *   addr - The address, as getaddrinfo() gives it.
 *   len  - Its length: one too short is not public.
 *
 ****************************************************************************/

bool pnut_http_public(FAR const struct sockaddr *addr, socklen_t len);

/****************************************************************************
 * Name: pnut_http_host_allowed
 *
 * Description:
 *   Whether a URL's host is one of a list's, as an app's manifest names
 *   them (RFC 0015): each a domain, which covers itself and the names
 *   under it ("example.com" covers "api.example.com", not
 *   "badexample.com"), or "any", which covers every host.  Names are
 *   compared without regard to case, and without a final dot.  An
 *   address, IPv4 or IPv6, in the list or as the host, covers and is
 *   covered only by the same address, written the same; "any" covers it
 *   too.
 *
 * Input Parameters:
 *   hosts  - The list.
 *   nhosts - Its length; none covers nothing.
 *   host   - The host, as pnut_http_parse_url() gives it.
 *
 ****************************************************************************/

bool pnut_http_host_allowed(FAR const char *const *hosts, size_t nhosts,
                            FAR const char *host);

/****************************************************************************
 * Name: pnut_http_escape
 *
 * Description:
 *   Words escaped for a URL's query, "bread & butter" as
 *   "bread%20%26%20butter": every byte but RFC 3986's unreserved
 *   characters, those of UTF-8 letters among them, as %XX.
 *
 * Input Parameters:
 *   dst   - Where to write it, with a NUL.
 *   size  - dst's size: three bytes for each of words' and one always do.
 *   words - What to escape.
 *
 * Returned Value:
 *   The bytes written, without the NUL; -ENAMETOOLONG when they do not
 *   fit, dst then of no use.
 *
 ****************************************************************************/

int pnut_http_escape(FAR char *dst, size_t size, FAR const char *words);

#endif /* __PNUT_OS_LIB_PNUT_HTTP_H */
