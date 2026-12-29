/****************************************************************************
 * pnut-os/src/lib/http.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A client of plain HTTP for worker threads (pnut/http.h): one blocking
 * GET at a time, its body read as it comes.  The socket does not block;
 * every wait polls it and the client's eventfd, which pnut_http_cancel()
 * writes, with the wait's timeout.  Each address the host's name gives is
 * checked before a socket is made for it, the address connected to: no
 * second lookup can give another.  The caller's local addresses are for
 * its URL, and for a redirect from a server at a local address alone.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#include <pnut/http.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A chunk's size line, at most, with its extensions */

#define HTTP_CHUNK_LINE  1024

#ifndef MSG_NOSIGNAL
#  define MSG_NOSIGNAL   0
#endif

#define HTTP_COUNT(a)    (sizeof(a) / sizeof((a)[0]))

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* Where the body's reading is */

enum http_state_e
{
  HTTP_IDLE = 0,                  /* No response */
  HTTP_LENGTH,                    /* http->left bytes of a body */
  HTTP_CLOSE,                     /* A body until the server closes */
  HTTP_CHUNK_SIZE,                /* A chunk's size line next */
  HTTP_CHUNK_DATA,                /* http->left bytes of a chunk */
  HTTP_CHUNK_END,                 /* The line ending a chunk's bytes */
  HTTP_TRAILER,                   /* The trailer's lines, to an empty one,
                                   * http->left bytes at most */
  HTTP_DONE                       /* The body's end */
};

/* IPv4 addresses whose first bits are net's */

struct http_range_s
{
  uint32_t net;
  uint8_t bits;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The IPv4 addresses that are not public (pnut_http_public()), from
 * IANA's registry of special-purpose addresses
 */

static const struct http_range_s g_http_local4[] =
{
  { 0x00000000, 8 },              /* 0/8: "this network" */
  { 0x0a000000, 8 },              /* 10/8: private */
  { 0x64400000, 10 },             /* 100.64/10: an operator's NAT */
  { 0x7f000000, 8 },              /* 127/8: loopback */
  { 0xa9fe0000, 16 },             /* 169.254/16: link-local */
  { 0xac100000, 12 },             /* 172.16/12: private */
  { 0xc0000000, 24 },             /* 192.0.0/24: the IETF's protocols */
  { 0xc0a80000, 16 },             /* 192.168/16: private */
  { 0xc6120000, 15 },             /* 198.18/15: benchmarking */
  { 0xe0000000, 4 },              /* 224/4: multicast */
  { 0xf0000000, 4 },              /* 240/4: reserved; the broadcast */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether an IPv4 address, its 4 bytes, is public */

static bool http_public4(FAR const uint8_t *a)
{
  uint32_t addr;
  size_t i;

  addr = (uint32_t)a[0] << 24 | (uint32_t)a[1] << 16 |
         (uint32_t)a[2] << 8 | a[3];
  for (i = 0; i < HTTP_COUNT(g_http_local4); i++)
    {
      if (((addr ^ g_http_local4[i].net) >>
           (32 - g_http_local4[i].bits)) == 0)
        {
          return false;
        }
    }

  return true;
}

/* Whether an IPv6 address, its 16 bytes, is public: one that carries an
 * IPv4 address judged as that address, any other global unicast only
 */

static bool http_public6(FAR const uint8_t *a)
{
  static const uint8_t mapped[12] =
  {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff
  };

  static const uint8_t translated[12] =
  {
    0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0
  };

  static const uint8_t nat64[12] =
  {
    0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0
  };

  /* An IPv4 address in its last 4 bytes, mapped (::ffff:0:0/96),
   * translated (::ffff:0:0:0/96) or NAT64's (64:ff9b::/96): as that
   * address
   */

  if (memcmp(a, mapped, 12) == 0 || memcmp(a, translated, 12) == 0 ||
      memcmp(a, nat64, 12) == 0)
    {
      return http_public4(a + 12);
    }

  /* 6to4 (2002::/16): as the IPv4 address in its bytes 2 to 5 */

  if (a[0] == 0x20 && a[1] == 0x02)
    {
      return http_public4(a + 2);
    }

  /* Teredo (2001::/32), a tunnel through any IPv4 address, and
   * documentation's (2001:db8::/32)
   */

  if (a[0] == 0x20 && a[1] == 0x01 &&
      ((a[2] == 0 && a[3] == 0) || (a[2] == 0x0d && a[3] == 0xb8)))
    {
      return false;
    }

  /* Global unicast (2000::/3) only.  Outside it: ::/96 (::, ::1, the old
   * IPv4-compatible addresses), the local NAT64s' (64:ff9b:1::/48),
   * fc00::/7 (unique local), fe80::/10 (link-local), fec0::/10
   * (site-local, old), ff00::/8 (multicast) and those not given out
   */

  return (a[0] & 0xe0) == 0x20;
}

/* A name's length without a final dot */

static size_t http_name_len(FAR const char *name)
{
  size_t n = strlen(name);

  if (n > 0 && name[n - 1] == '.')
    {
      n--;
    }

  return n;
}

/* Whether a host is an IPv4 or IPv6 address, not a name */

static bool http_is_address(FAR const char *host)
{
  uint8_t addr[16];

  return inet_pton(AF_INET, host, addr) == 1 ||
         inet_pton(AF_INET6, host, addr) == 1;
}

static void http_close(FAR struct pnut_http_s *http)
{
  if (http->fd >= 0)
    {
      close(http->fd);
      http->fd = -1;
    }

  http->state = HTTP_IDLE;
  http->pos = 0;
  http->len = 0;
}

static uint64_t http_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* The time left to the deadline, in ms, at most ms (negative for no
 * limit): ms when there is none; -ETIMEDOUT when it has passed
 */

static int http_left(FAR struct pnut_http_s *http, int ms)
{
  uint64_t now;

  if (http->end == 0)
    {
      return ms;
    }

  now = http_now();
  if (now >= http->end)
    {
      return -ETIMEDOUT;
    }

  if (ms < 0 || http->end - now < (uint64_t)ms)
    {
      ms = http->end - now > INT_MAX ? INT_MAX : (int)(http->end - now);
    }

  return ms;
}

/* Wait for the socket, the cancel or the time to pass: ms, or the
 * deadline's time left if less
 */

static int http_wait(FAR struct pnut_http_s *http, short events, int ms)
{
  struct pollfd fds[2];
  int wait;
  int ret;

  for (; ; )
    {
      if (http->cancelled)
        {
          return -ECANCELED;
        }

      wait = http_left(http, ms);
      if (wait == -ETIMEDOUT)
        {
          return wait;
        }

      fds[0].fd = http->fd;
      fds[0].events = events;
      fds[0].revents = 0;
      fds[1].fd = http->wake;
      fds[1].events = POLLIN;
      fds[1].revents = 0;

      ret = poll(fds, 2, wait);
      if (ret < 0)
        {
          if (errno == EINTR)
            {
              continue;
            }

          return -errno;
        }

      if (http->cancelled || fds[1].revents != 0)
        {
          return -ECANCELED;
        }

      return ret == 0 ? -ETIMEDOUT : OK;
    }
}

/* Receive what has come, up to len bytes: 0 when the server has closed */

static ssize_t http_recv(FAR struct pnut_http_s *http, FAR void *buf,
                         size_t len)
{
  ssize_t n;
  int ret;

  for (; ; )
    {
      ret = http_wait(http, POLLIN, http->read_ms);
      if (ret < 0)
        {
          return ret;
        }

      n = recv(http->fd, buf, len, 0);
      if (n >= 0)
        {
          return n;
        }

      if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        {
          return -errno;
        }
    }
}

static int http_send(FAR struct pnut_http_s *http, FAR const char *data,
                     size_t len)
{
  ssize_t n;
  int ret;

  while (len > 0)
    {
      ret = http_wait(http, POLLOUT, http->read_ms);
      if (ret < 0)
        {
          return ret;
        }

      n = send(http->fd, data, len, MSG_NOSIGNAL);
      if (n < 0)
        {
          if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            {
              continue;
            }

          return -errno;
        }

      data += n;
      len -= n;
    }

  return OK;
}

/* Read a line into http->line, without its CR LF, cut short if longer
 * (*cut), the rest of it read and dropped; more than max bytes in all is
 * not HTTP.  *used is what was read of it, on an error too.
 */

static int http_line(FAR struct pnut_http_s *http, size_t max,
                     FAR size_t *used, FAR bool *cut)
{
  size_t n = 0;
  size_t total = 0;
  ssize_t got;
  char c;

  *cut  = false;
  *used = 0;
  for (; ; )
    {
      if (http->pos >= http->len)
        {
          got = http_recv(http, http->buf, sizeof(http->buf));
          if (got <= 0)
            {
              return got < 0 ? (int)got : -EIO;
            }

          http->pos = 0;
          http->len = (uint16_t)got;
        }

      c = http->buf[http->pos++];
      *used = ++total;
      if (total > max)
        {
          return -EPROTO;
        }

      if (c == '\n')
        {
          break;
        }

      if (n < sizeof(http->line) - 1)
        {
          http->line[n++] = c;
        }
      else if (c != '\r')
        {
          *cut = true;
        }
    }

  if (n > 0 && http->line[n - 1] == '\r')
    {
      n--;
    }

  http->line[n] = '\0';
  return OK;
}

/* Copy a header's value, cut short at a whole UTF-8 character, control
 * characters as spaces
 */

static void http_copy(FAR char *dst, size_t size, FAR const char *src)
{
  size_t n = strlen(src);
  size_t i;

  if (n >= size)
    {
      n = size - 1;
      while (n > 0 && ((uint8_t)src[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  for (i = 0; i < n; i++)
    {
      dst[i] = (uint8_t)src[i] < 0x20 || src[i] == 0x7f ? ' ' : src[i];
    }

  dst[n] = '\0';
}

static bool http_has_word(FAR const char *text, FAR const char *word)
{
  size_t n = strlen(word);

  for (; *text != '\0'; text++)
    {
      if (strncasecmp(text, word, n) == 0)
        {
          return true;
        }
    }

  return false;
}

/* The status line: "HTTP/1.x NNN ..." or "ICY NNN ..." */

static int http_status(FAR struct pnut_http_s *http)
{
  FAR const char *p = http->line;

  if (strncmp(p, "HTTP/1.", 7) == 0 && isdigit((uint8_t)p[7]))
    {
      p += 8;
    }
  else if (strncmp(p, "ICY", 3) == 0)
    {
      p += 3;
      http->icy = true;
    }
  else
    {
      return -EPROTO;
    }

  if (*p != ' ')
    {
      return -EPROTO;
    }

  while (*p == ' ')
    {
      p++;
    }

  if (!isdigit((uint8_t)p[0]) || !isdigit((uint8_t)p[1]) ||
      !isdigit((uint8_t)p[2]) || isdigit((uint8_t)p[3]) || p[0] == '0')
    {
      return -EPROTO;
    }

  http->status = (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
  return OK;
}

/* A header line: the fields kept; a Location cut short is too long */

static void http_header(FAR struct pnut_http_s *http, bool cut,
                        FAR bool *longloc)
{
  FAR char *name = http->line;
  FAR char *value;
  FAR char *end;
  long long length;

  value = strchr(name, ':');
  if (value == NULL)
    {
      return;
    }

  *value++ = '\0';
  while (*value == ' ' || *value == '\t')
    {
      value++;
    }

  end = value + strlen(value);
  while (end > value && (*(end - 1) == ' ' || *(end - 1) == '\t'))
    {
      end--;
      *end = '\0';
    }

  if (strcasecmp(name, "Content-Type") == 0)
    {
      http_copy(http->type, sizeof(http->type), value);
    }
  else if (strcasecmp(name, "Content-Length") == 0)
    {
      if (isdigit((uint8_t)*value))
        {
          errno = 0;
          length = strtoll(value, &end, 10);
          if (errno == 0 && *end == '\0' && length >= 0)
            {
              http->length = length;
            }
        }
    }
  else if (strcasecmp(name, "Transfer-Encoding") == 0)
    {
      http->chunked = http_has_word(value, "chunked");
    }
  else if (strcasecmp(name, "Location") == 0)
    {
      *longloc = cut || strlen(value) >= sizeof(http->location);
      if (!*longloc)
        {
          strcpy(http->location, value);
        }
    }
  else if (strcasecmp(name, "icy-br") == 0)
    {
      http->bitrate = atoi(value);
      if (http->bitrate < 0 || http->bitrate > 100000)
        {
          http->bitrate = 0;
        }
    }
  else if (strcasecmp(name, "icy-name") == 0)
    {
      http_copy(http->name, sizeof(http->name), value);
    }
}

static bool http_redirect(int status)
{
  return status == 301 || status == 302 || status == 303 ||
         status == 307 || status == 308;
}

/* The response's status and headers */

static int http_response(FAR struct pnut_http_s *http)
{
  size_t budget = PNUT_HTTP_HEADERS;
  size_t used;
  bool longloc = false;
  bool cut;
  int ret;

  ret = http_line(http, budget, &used, &cut);
  if (ret < 0)
    {
      return ret;
    }

  budget -= used;
  ret = http_status(http);
  if (ret < 0)
    {
      return ret;
    }

  for (; ; )
    {
      ret = http_line(http, budget, &used, &cut);
      if (ret < 0)
        {
          return ret;
        }

      budget -= used;
      if (http->line[0] == '\0')
        {
          break;
        }

      http_header(http, cut, &longloc);
    }

  if (http_redirect(http->status) && longloc)
    {
      return -ENAMETOOLONG;
    }

  return OK;
}

/* The host as the Host header and a URL name it: an IPv6 address in
 * brackets, the port unless it is 80
 */

static void http_hostport(FAR const struct pnut_http_url_s *parts,
                          FAR char *buf, size_t size)
{
  bool v6 = strchr(parts->host, ':') != NULL;

  if (parts->port == 80)
    {
      snprintf(buf, size, v6 ? "[%s]" : "%s", parts->host);
    }
  else
    {
      snprintf(buf, size, v6 ? "[%s]:%u" : "%s:%u", parts->host,
               parts->port);
    }
}

/* The request, headers its caller's own (NULL for none), built in
 * http->buf before anything is looked up, so that one too long for it
 * fails before the network is used: its length
 */

static int http_request(FAR struct pnut_http_s *http,
                        FAR const struct pnut_http_url_s *parts,
                        FAR const char *headers)
{
  static const char hex[] = "0123456789ABCDEF";
  FAR const char *p;
  size_t size = sizeof(http->buf);
  size_t n;
  uint8_t c;
  int ret;

  /* The path, from the URL to its fragment, bytes no URL may hold
   * escaped: a space, a control character, past ASCII
   */

  n = 4;
  memcpy(http->buf, "GET ", n);
  if (parts->path[0] != '/')
    {
      http->buf[n++] = '/';
    }

  for (p = parts->path; *p != '\0' && *p != '#'; p++)
    {
      if (n + 3 >= size)
        {
          return -ENAMETOOLONG;
        }

      c = (uint8_t)*p;
      if (c <= 0x20 || c >= 0x7f)
        {
          http->buf[n++] = '%';
          http->buf[n++] = hex[c >> 4];
          http->buf[n++] = hex[c & 0xf];
        }
      else
        {
          http->buf[n++] = (char)c;
        }
    }

  http_hostport(parts, http->line, sizeof(http->line));
  ret = snprintf(http->buf + n, size - n,
                 " HTTP/1.1\r\nHost: %s\r\n%s%s%s%sAccept: */*\r\n"
                 "Connection: close\r\n\r\n",
                 http->line, http->agent != NULL ? "User-Agent: " : "",
                 http->agent != NULL ? http->agent : "",
                 http->agent != NULL ? "\r\n" : "",
                 headers != NULL ? headers : "");
  if (ret < 0 || (size_t)ret >= size - n)
    {
      return -ENAMETOOLONG;
    }

  return n + ret;
}

/* Connect to one of the host's addresses, a local one only when local is
 * set; *public says whether the address connected to is public
 */

static int http_connect(FAR struct pnut_http_s *http,
                        FAR const struct pnut_http_url_s *parts, bool local,
                        FAR bool *public)
{
  FAR struct addrinfo *res;
  FAR struct addrinfo *ai;
  struct addrinfo hints;
  socklen_t optlen;
  char port[8];
  bool tried = false;
  bool pub = true;
  int err = -ENXIO;
  int soerr;
  int fd;
  int ret;

  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  snprintf(port, sizeof(port), "%u", parts->port);

  /* The deadline passed or the get cancelled meanwhile: said before
   * what the lookup found, or that it found nothing
   */

  ret = getaddrinfo(parts->host, port, &hints, &res);
  if (http_left(http, 0) == -ETIMEDOUT || http->cancelled)
    {
      if (ret == 0)
        {
          freeaddrinfo(res);
        }

      return http->cancelled ? -ECANCELED : -ETIMEDOUT;
    }

  if (ret != 0)
    {
      return -ENXIO;
    }

  for (ai = res; ai != NULL; ai = ai->ai_next)
    {
      /* An address that is not public is skipped unless allowed; -EACCES
       * when no address was left to try
       */

      pub = pnut_http_public(ai->ai_addr, ai->ai_addrlen);
      if (!local && !pub)
        {
          if (!tried)
            {
              err = -EACCES;
            }

          continue;
        }

      tried = true;
      fd = socket(ai->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
                  0);
      if (fd < 0)
        {
          err = -errno;
          continue;
        }

      http->fd = fd;
      if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
        {
          err = OK;
          break;
        }

      if (errno != EINPROGRESS)
        {
          err = -errno;
        }
      else
        {
          err = http_wait(http, POLLOUT, http->connect_ms);
          if (err == OK)
            {
              soerr = 0;
              optlen = sizeof(soerr);
              if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &optlen) < 0)
                {
                  soerr = errno;
                }

              if (soerr == 0)
                {
                  break;
                }

              err = -soerr;
            }
        }

      http_close(http);
      if (err == -ECANCELED)
        {
          break;
        }
    }

  /* Connected: to the address checked last */

  if (err == OK)
    {
      *public = pub;
    }

  freeaddrinfo(res);
  return err;
}

/* The URL a redirect's Location names, from the URL redirected, into
 * http->url
 */

static int http_follow(FAR struct pnut_http_s *http,
                       FAR const struct pnut_http_url_s *parts)
{
  FAR const char *loc = http->location;
  FAR const char *path = parts->path;
  char base[PNUT_HTTP_HOST_MAX + 8];
  size_t dir;
  int ret;

  if (strncasecmp(loc, "https://", 8) == 0)
    {
      return -EPROTONOSUPPORT;
    }

  http_hostport(parts, base, sizeof(base));

  if (strncmp(loc, "//", 2) == 0)
    {
      ret = snprintf(http->line, sizeof(http->line), "http:%s", loc);
    }
  else if (loc[strcspn(loc, ":/?#")] == ':')
    {
      /* A scheme of its own: http://, or one that is refused */

      ret = snprintf(http->line, sizeof(http->line), "%s", loc);
    }
  else if (loc[0] == '/')
    {
      ret = snprintf(http->line, sizeof(http->line), "http://%s%s", base,
                     loc);
    }
  else
    {
      /* Relative to the path's directory */

      dir = strcspn(path, "?#");
      while (dir > 0 && path[dir - 1] != '/')
        {
          dir--;
        }

      ret = snprintf(http->line, sizeof(http->line), "http://%s%s%.*s%s",
                     base, dir == 0 ? "/" : "", (int)dir, path, loc);
    }

  if (ret < 0 || (size_t)ret >= sizeof(http->url))
    {
      return -ENAMETOOLONG;
    }

  strcpy(http->url, http->line);
  return OK;
}

/* Whether a redirect's URL, in http->url, has the origin of the one
 * redirected: its host, whatever the case, and its port.  A name written
 * otherwise, with a final dot say, is another; so is a URL that cannot be
 * taken apart, which the get then refuses.
 */

static bool http_same_origin(FAR const struct pnut_http_s *http,
                             FAR const struct pnut_http_url_s *from)
{
  struct pnut_http_url_s to;

  return pnut_http_parse_url(http->url, &to) == OK &&
         to.port == from->port && strcasecmp(to.host, from->host) == 0;
}

/* Copy out what the read-ahead holds, or receive into buf */

static ssize_t http_body(FAR struct pnut_http_s *http, FAR void *buf,
                         size_t len)
{
  size_t n;

  if (http->pos < http->len)
    {
      n = http->len - http->pos;
      if (n > len)
        {
          n = len;
        }

      memcpy(buf, http->buf + http->pos, n);
      http->pos += n;
      return n;
    }

  return http_recv(http, buf, len);
}

/* A chunk's size line: hexadecimal, extensions after a ';' */

static int http_chunk_size(FAR struct pnut_http_s *http)
{
  FAR const char *p = http->line;
  int64_t size = 0;
  int digit;

  while (*p == ' ' || *p == '\t')
    {
      p++;
    }

  if (!isxdigit((uint8_t)*p))
    {
      return -EPROTO;
    }

  for (; isxdigit((uint8_t)*p); p++)
    {
      digit = isdigit((uint8_t)*p) ? *p - '0' :
                                     tolower((uint8_t)*p) - 'a' + 10;
      if (size > (INT64_MAX >> 4))
        {
          return -EPROTO;
        }

      size = (size << 4) | digit;
    }

  if (*p != '\0' && *p != ';' && *p != ' ' && *p != '\t')
    {
      return -EPROTO;
    }

  /* After the last chunk, the trailer: all its lines together held to
   * what the headers are, or lines without end would hold a caller with
   * no deadline for ever
   */

  if (size == 0)
    {
      http->left = PNUT_HTTP_HEADERS;
      http->state = HTTP_TRAILER;
    }
  else
    {
      http->left = size;
      http->state = HTTP_CHUNK_DATA;
    }

  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_http_init(FAR struct pnut_http_s *http, FAR const char *agent,
                   int connect_ms, int read_ms)
{
  memset(http, 0, sizeof(*http));
  http->agent = agent;
  http->connect_ms = connect_ms;
  http->read_ms = read_ms;
  http->fd = -1;
  http->length = -1;

  http->wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (http->wake < 0)
    {
      return -errno;
    }

  return OK;
}

void pnut_http_deinit(FAR struct pnut_http_s *http)
{
  http_close(http);
  if (http->wake >= 0)
    {
      close(http->wake);
      http->wake = -1;
    }
}

void pnut_http_deadline(FAR struct pnut_http_s *http, uint32_t ms)
{
  http->end = ms == 0 ? 0 : http_now() + ms;
}

void pnut_http_cancel(FAR struct pnut_http_s *http)
{
  uint64_t one = 1;
  ssize_t n;

  http->cancelled = true;
  n = write(http->wake, &one, sizeof(one));
  (void)n;
}

int pnut_http_parse_url(FAR const char *url,
                        FAR struct pnut_http_url_s *parts)
{
  FAR const char *host;
  FAR const char *p;
  FAR char *end;
  unsigned long port;
  size_t n;
  size_t i;

  if (strncasecmp(url, "https://", 8) == 0)
    {
      return -EPROTONOSUPPORT;
    }

  if (strncasecmp(url, "http://", 7) != 0)
    {
      return -EINVAL;
    }

  if (strlen(url) >= PNUT_HTTP_URL_MAX)
    {
      return -ENAMETOOLONG;
    }

  p = url + 7;
  if (*p == '[')
    {
      host = p + 1;
      p = strchr(host, ']');
      if (p == NULL)
        {
          return -EINVAL;
        }

      n = p - host;
      p++;
    }
  else
    {
      host = p;
      n = strcspn(p, ":/?#");
      p += n;
    }

  if (n == 0)
    {
      return -EINVAL;
    }

  if (n >= sizeof(parts->host))
    {
      return -ENAMETOOLONG;
    }

  /* No user in the URL, no space nor control character in the name */

  for (i = 0; i < n; i++)
    {
      if ((uint8_t)host[i] <= 0x20 || host[i] == 0x7f || host[i] == '@' ||
          host[i] == '[' || host[i] == ']')
        {
          return -EINVAL;
        }
    }

  memcpy(parts->host, host, n);
  parts->host[n] = '\0';
  parts->port = 80;

  if (*p == ':')
    {
      p++;
      if (!isdigit((uint8_t)*p))
        {
          return -EINVAL;
        }

      port = strtoul(p, &end, 10);
      if (port == 0 || port > 65535)
        {
          return -EINVAL;
        }

      parts->port = (uint16_t)port;
      p = end;
    }

  if (*p != '\0' && *p != '/' && *p != '?' && *p != '#')
    {
      return -EINVAL;
    }

  parts->path = p;
  return OK;
}

bool pnut_http_public(FAR const struct sockaddr *addr, socklen_t len)
{
  struct sockaddr_in6 in6;
  struct sockaddr_in in;

  if (len < sizeof(sa_family_t))
    {
      return false;
    }

  if (addr->sa_family == AF_INET && len >= sizeof(in))
    {
      memcpy(&in, addr, sizeof(in));
      return http_public4((FAR const uint8_t *)&in.sin_addr);
    }

  if (addr->sa_family == AF_INET6 && len >= sizeof(in6))
    {
      memcpy(&in6, addr, sizeof(in6));
      return http_public6(in6.sin6_addr.s6_addr);
    }

  return false;
}

bool pnut_http_host_allowed(FAR const char *const *hosts, size_t nhosts,
                            FAR const char *host)
{
  bool address = http_is_address(host);
  size_t hlen = http_name_len(host);
  size_t dlen;
  size_t i;

  for (i = 0; i < nhosts; i++)
    {
      if (strcmp(hosts[i], "any") == 0)
        {
          return true;
        }

      if (address || http_is_address(hosts[i]))
        {
          if (strcasecmp(hosts[i], host) == 0)
            {
              return true;
            }

          continue;
        }

      /* The domain itself, or a name under it: the domain after a dot */

      dlen = http_name_len(hosts[i]);
      if (dlen == 0 || dlen > hlen)
        {
          continue;
        }

      if (strncasecmp(host + hlen - dlen, hosts[i], dlen) == 0 &&
          (dlen == hlen || host[hlen - dlen - 1] == '.'))
        {
          return true;
        }
    }

  return false;
}

int pnut_http_get(FAR struct pnut_http_s *http, FAR const char *url)
{
  struct pnut_http_url_s parts;
  FAR const char *headers = http->headers;
  bool local = http->local;
  bool public = true;
  int len;
  int ret;

  http_close(http);
  http->status = 0;
  http->icy = false;
  http->chunked = false;
  http->length = -1;
  http->bitrate = 0;
  http->redirects = 0;
  http->type[0] = '\0';
  http->name[0] = '\0';

  if (http->cancelled)
    {
      return -ECANCELED;
    }

  if (strlen(url) >= sizeof(http->url))
    {
      return -ENAMETOOLONG;
    }

  memmove(http->url, url, strlen(url) + 1);

  for (; ; )
    {
      ret = pnut_http_parse_url(http->url, &parts);
      if (ret < 0)
        {
          return ret;
        }

      /* Only the caller's hosts, a redirect's too: nothing looked up or
       * sent elsewhere
       */

      if (http->hosts != NULL &&
          !pnut_http_host_allowed(http->hosts, http->nhosts, parts.host))
        {
          return -EPERM;
        }

      /* Past the deadline: nothing more looked up, a redirect's name */

      if (http_left(http, 0) == -ETIMEDOUT)
        {
          return -ETIMEDOUT;
        }

      len = http_request(http, &parts, headers);
      if (len < 0)
        {
          return len;
        }

      ret = http_connect(http, &parts, local, &public);
      if (ret < 0)
        {
          return ret;
        }

      http->location[0] = '\0';
      ret = http_send(http, http->buf, len);
      if (ret == OK)
        {
          ret = http_response(http);
        }

      if (ret < 0)
        {
          http_close(http);
          return ret;
        }

      if (!http_redirect(http->status) || http->location[0] == '\0')
        {
          break;
        }

      /* Followed afresh: this response's fields are not the next one's */

      http_close(http);
      if (http->redirects == PNUT_HTTP_REDIRECTS)
        {
          return -ELOOP;
        }

      ret = http_follow(http, &parts);
      if (ret < 0)
        {
          return ret;
        }

      /* The caller's headers are for its URL's origin: a key in one is
       * not another server's to read.  Dropped at the first redirect that
       * leaves it, for the rest of the chain: where one back leads was
       * chosen by the other server.
       */

      if (!http_same_origin(http, &parts))
        {
          headers = NULL;
        }

      /* The caller's local addresses are for its URL.  A redirect may
       * lead to one only from a server at one: a public server's may not
       * reach the owner's network or the phone itself.
       */

      local = http->local && !public;
      http->redirects++;
      http->status = 0;
      http->icy = false;
      http->chunked = false;
      http->length = -1;
      http->bitrate = 0;
      http->type[0] = '\0';
      http->name[0] = '\0';
    }

  if (http->status < 200 || http->status == 204 || http->status == 304)
    {
      http->state = HTTP_DONE;
    }
  else if (http->chunked)
    {
      http->state = HTTP_CHUNK_SIZE;
    }
  else if (http->length >= 0)
    {
      http->left = http->length;
      http->state = http->length > 0 ? HTTP_LENGTH : HTTP_DONE;
    }
  else
    {
      http->state = HTTP_CLOSE;
    }

  return OK;
}

ssize_t pnut_http_read(FAR struct pnut_http_s *http, FAR void *buf,
                       size_t len)
{
  size_t used;
  ssize_t n;
  bool cut;
  int ret;

  if (http->cancelled)
    {
      return -ECANCELED;
    }

  for (; ; )
    {
      switch (http->state)
        {
          case HTTP_IDLE:
            return -ENOTCONN;

          case HTTP_DONE:
            return 0;

          case HTTP_CLOSE:
            n = http_body(http, buf, len);
            if (n == 0 && len > 0)
              {
                http->state = HTTP_DONE;
              }

            return n;

          case HTTP_LENGTH:
          case HTTP_CHUNK_DATA:
            if (len == 0)
              {
                return 0;
              }

            n = http_body(http, buf, (int64_t)len < http->left ?
                                     len : (size_t)http->left);
            if (n <= 0)
              {
                return n < 0 ? n : -EIO;
              }

            http->left -= n;
            if (http->left == 0)
              {
                http->state = http->state == HTTP_LENGTH ? HTTP_DONE :
                                                           HTTP_CHUNK_END;
              }

            return n;

          case HTTP_CHUNK_SIZE:
            ret = http_line(http, HTTP_CHUNK_LINE, &used, &cut);
            if (ret == OK)
              {
                ret = http_chunk_size(http);
              }

            if (ret < 0)
              {
                return ret;
              }

            break;

          case HTTP_CHUNK_END:
            ret = http_line(http, HTTP_CHUNK_LINE, &used, &cut);
            if (ret < 0)
              {
                return ret;
              }

            if (http->line[0] != '\0')
              {
                return -EPROTO;
              }

            http->state = HTTP_CHUNK_SIZE;
            break;

          case HTTP_TRAILER:
            if (http->left == 0)
              {
                return -EPROTO;   /* Past it, called again after or not */
              }

            /* What a line that fails took counts too */

            ret = http_line(http, (size_t)http->left, &used, &cut);
            http->left -= (int64_t)used < http->left ? (int64_t)used :
                                                       http->left;
            if (ret < 0)
              {
                return ret;
              }

            if (http->line[0] == '\0')
              {
                http->state = HTTP_DONE;
              }

            break;

          default:
            return -EINVAL;
        }
    }
}

int pnut_http_escape(FAR char *dst, size_t size, FAR const char *words)
{
  static const char hex[] = "0123456789ABCDEF";
  size_t n = 0;
  uint8_t c;

  for (; *words != '\0'; words++)
    {
      c = (uint8_t)*words;
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
          c == '~')
        {
          if (n + 1 >= size)
            {
              return -ENAMETOOLONG;
            }

          dst[n++] = (char)c;
        }
      else
        {
          if (n + 3 >= size)
            {
              return -ENAMETOOLONG;
            }

          dst[n++] = '%';
          dst[n++] = hex[c >> 4];
          dst[n++] = hex[c & 0xf];
        }
    }

  if (size == 0)
    {
      return -ENAMETOOLONG;
    }

  dst[n] = '\0';
  return (int)n;
}
