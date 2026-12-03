/****************************************************************************
 * pnut-os/src/data/contacts_notify.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A missed call's notification (RFC 0020; RFC 0038 as the owner chose on
 * 2026-12-01): Contacts tells of each missed call once it is kept, and
 * this posts it for the Phone app, org.pnut.phone, on its "missed"
 * channel: titled with the contact's name (Telephony knows only the
 * number), "Missed call", when it rang, the contact's initials; opened,
 * the app shows Recent on that call.  Each call is a group of its own.
 * While Notifications is not reached the newest four wait.  Neither a
 * name nor a number is logged (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

#include "contacts_notify.h"

/* Its words, translated in the Phone app's domain (RFC 0037: the app's
 * own catalogue, which its service shares, as Messages does)
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)  dgettext(CNOTIFY_APP, s)
#else
#  define _(s)  (s)
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The length of the UTF-8 character at s (1 for a stray byte) */

static size_t cnotify_char_len(FAR const char *s)
{
  uint8_t c = (uint8_t)s[0];
  size_t n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 :
             c >= 0xc0 ? 2 : 1;
  size_t i;

  for (i = 1; i < n; i++)
    {
      if (((uint8_t)s[i] & 0xc0) != 0x80)
        {
          return 1;
        }
    }

  return n;
}

static size_t cnotify_put_char(FAR const char *s, FAR char *out, size_t o,
                               size_t size)
{
  size_t n = cnotify_char_len(s);

  if (o + n >= size)
    {
      return o;
    }

  memcpy(out + o, s, n);
  if (n == 1 && out[o] >= 'a' && out[o] <= 'z')
    {
      out[o] = out[o] - 'a' + 'A';
    }

  out[o + n] = '\0';
  return o + n;
}

/* A name's initials, as the Phone app's: the first and the last word's
 * first letters, or one word's first two; none for a number
 */

static void cnotify_initials(FAR const char *name, FAR char *out,
                             size_t size)
{
  FAR const char *last = NULL;
  FAR const char *p;
  size_t o;

  out[0] = '\0';
  while (*name == ' ')
    {
      name++;
    }

  if (*name == '\0' || *name == '+' || (*name >= '0' && *name <= '9'))
    {
      return;
    }

  for (p = name; *p != '\0'; p++)
    {
      if (p[0] == ' ' && p[1] != ' ' && p[1] != '\0')
        {
          last = p + 1;
        }
    }

  o = cnotify_put_char(name, out, 0, size);
  if (last == NULL)
    {
      last = name + cnotify_char_len(name);
      if (*last == '\0' || *last == ' ')
        {
          return;
        }
    }

  cnotify_put_char(last, out, o, size);
}

static void cnotify_posted(FAR struct pnut_notifications_client_s *client,
                           int status,
                           FAR const pnut_notifications_post_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct cnotify_s *n = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&n->module, PNUT_LOG_WARNING,
               "missed call not posted: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

/* One missed call posted */

static int cnotify_post(FAR struct cnotify_s *n,
                        FAR const struct cnotify_call_s *c)
{
  FAR pnut_notifications_post_request_t *req = &n->post;
  FAR pnut_notification_t *nt = &req->notification;
  int ret;

  memset(req, 0, sizeof(*req));
  req->has_notification = true;
  strlcpy(nt->app, CNOTIFY_APP, sizeof(nt->app));
  strlcpy(nt->channel, CNOTIFY_CHANNEL, sizeof(nt->channel));
  snprintf(nt->group, sizeof(nt->group), "missed-%" PRIu32, c->call);
  strlcpy(nt->title, c->name[0] != '\0' ? c->name :
                     c->number[0] != '\0' ? c->number :
                     _("Unknown caller"), sizeof(nt->title));
  strlcpy(nt->text, _("Missed call"), sizeof(nt->text));
  if (c->name[0] != '\0')
    {
      cnotify_initials(c->name, nt->lead, sizeof(nt->lead));
    }

  nt->time     = c->began;
  nt->has_main = true;
  strlcpy(nt->main.name, CNOTIFY_ACTION, sizeof(nt->main.name));
  nt->main.data.bytes[0] = (uint8_t)c->call;
  nt->main.data.bytes[1] = (uint8_t)(c->call >> 8);
  nt->main.data.bytes[2] = (uint8_t)(c->call >> 16);
  nt->main.data.bytes[3] = (uint8_t)(c->call >> 24);
  nt->main.data.size = 4;

  ret = pnut_notifications_post(&n->notifs, req, 0, cnotify_posted, n);
  if (ret < 0)
    {
      pnut_log(&n->module, PNUT_LOG_WARNING,
               "missed call %" PRIu32 " not posted: %d", c->call, ret);
    }
  else
    {
      pnut_log(&n->module, PNUT_LOG_INFO, "missed call %" PRIu32
               " posted", c->call);
    }

  return ret;
}

/* Those waiting, posted once Notifications is reached */

static void cnotify_flush(FAR struct cnotify_s *n)
{
  while (n->nwaiting > 0 && n->open &&
         pnut_client_connected(n->notifs.client))
    {
      if (cnotify_post(n, &n->waiting[0]) < 0)
        {
          return;
        }

      memmove(&n->waiting[0], &n->waiting[1],
              (n->nwaiting - 1) * sizeof(n->waiting[0]));
      n->nwaiting--;
    }
}

static void cnotify_state(FAR struct pnut_notifications_client_s *client,
                          bool connected, FAR void *arg)
{
  if (connected)
    {
      cnotify_flush(arg);
    }
}

static int cnotify_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct cnotify_s *n = (FAR struct cnotify_s *)module;
  int ret;

  ret = pnut_notifications_connect(loop, n->service, cnotify_state, n,
                                   &n->notifs);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING,
               "No Notifications: %d; no missed call posted", ret);
    }
  else
    {
      n->open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void cnotify_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct cnotify_s *n = (FAR struct cnotify_s *)module;

  if (n->open)
    {
      pnut_notifications_disconnect(&n->notifs);
      n->open = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void cnotify_init(FAR struct cnotify_s *n, FAR const char *service)
{
  memset(n, 0, sizeof(*n));
  n->module.name  = "phone-notify";
  n->module.start = cnotify_start;
  n->module.stop  = cnotify_stop;
  n->service      = service;
}

void cnotify_missed(FAR void *arg, FAR const struct contacts_missed_s *m)
{
  FAR struct cnotify_s *n = arg;
  FAR struct cnotify_call_s *c;

  /* Full: the oldest waiting gives way */

  if (n->nwaiting == CNOTIFY_WAITING)
    {
      memmove(&n->waiting[0], &n->waiting[1],
              (CNOTIFY_WAITING - 1) * sizeof(n->waiting[0]));
      n->nwaiting--;
    }

  c = &n->waiting[n->nwaiting++];
  memset(c, 0, sizeof(*c));
  c->call  = m->call;
  c->began = m->began;
  strlcpy(c->name, m->name != NULL ? m->name : "", sizeof(c->name));
  strlcpy(c->number, m->number != NULL ? m->number : "",
          sizeof(c->number));
  cnotify_flush(n);
}
