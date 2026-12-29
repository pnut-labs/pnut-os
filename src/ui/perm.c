/****************************************************************************
 * pnut-os/src/ui/perm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's own permission sheets (RFC 0019): the internet (RFC
 * 0015) and approximate location (RFC 0035), laid out as the
 * notifications' sheet is (notif.c, Proto-Perm-Notif) and asked through
 * the same gate: one question over the screen at a time, never while the
 * owner types (a Board's line has the keys, but nobody types while it is
 * empty), nor over options, a screen of layer 5, or the app's own sheet
 * that waits for the owner.  An app asks with the Ask method before it
 * first needs one (host.c); the sheet comes over its own screen, only
 * while that screen is on top, and names what the app's manifest gives:
 * its name, its reasons, a list that ends the system's sentence ("Notes
 * wants to use the internet for:"), its hosts, those an update added
 * first, counted when there is no room for all, and then listed by H.
 * Notifications' own sheet is made here too.  Settings opens the same
 * sheets for an answer changed there (scr_notif_set.c), so that an app is
 * never allowed the internet without its hosts and the notice in view.
 *
 * The owner's answers are the system UI's own, kept in a file as the
 * font's choice is: Allow and Don't allow are kept until Settings changes
 * them, but an Allow no longer stands once an update of the app names a
 * new host.  Back keeps nothing, and the app is not asked again until the
 * owner next opens it, which is known here and not to the app (RFC 0037).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#include <pnut/file.h>
#include <pnut/http.h>
#include <pnut/log.h>

#include "app.h"
#include "apptpl.h"
#include "blocks.h"
#include "host.h"
#include "perm.h"
#include "question.h"
#include "text.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A line of the file: the app's id, a space, a letter for each kind; and
 * after another space, with the internet allowed, its hosts
 */

#define PERM_LINE     (MANIFEST_ID_MAX + 1 + PERM_KINDS + 1 + \
                       PERM_HOSTS * PERM_HOST_MAX + 1)

/* A line read: one of a newer version's may have more letters */

#define PERM_LINE_MAX (PERM_LINE + 32)

#define PERM_CUT      "\xe2\x80\xa6"   /* An ellipsis: a reason cut */

#define PERM_ANY      "any"            /* For a host: every site */

#define PERM_BIT(k)   (1u << ((k) - PERM_INTERNET))

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool perm_kind_ok(int kind)
{
  return kind >= PERM_INTERNET && kind < PERM_INTERNET + PERM_KINDS;
}

static FAR struct perm_app_s *perm_find(FAR struct perm_s *p,
                                        FAR const char *app)
{
  int i;

  for (i = 0; p->apps != NULL && i < PERM_APPS; i++)
    {
      if (p->apps[i].app[0] != '\0' && strcmp(p->apps[i].app, app) == 0)
        {
          return &p->apps[i];
        }
    }

  return NULL;
}

/* A slot with nothing to say any more is given back */

static void perm_tidy(FAR struct perm_app_s *a)
{
  int k;

  for (k = 0; k < PERM_KINDS && a->answer[k] == PERM_ASK; k++)
    {
    }

  if (k == PERM_KINDS && a->away == 0)
    {
      free(a->hosts);
      memset(a, 0, sizeof(*a));
    }
}

/* The file: a line per app with an answer, "<id> <internet><location>",
 * each "-" (not asked), "y" or "n"; then, for an internet allowed, a space
 * and the hosts it was allowed for, a comma between them.  A kind added
 * later adds its letter at the end: a line of an older version has fewer
 * letters, the kinds it lacks not asked yet, and one of a newer version
 * more, those left out.
 */

static char perm_letter(uint8_t answer)
{
  return answer == PERM_ALLOWED ? 'y' : answer == PERM_DENIED ? 'n' : '-';
}

static uint8_t perm_unletter(char c)
{
  return c == 'y' ? PERM_ALLOWED : c == 'n' ? PERM_DENIED : PERM_ASK;
}

/* Whether a line's hosts are what perm_save() writes: each a domain, or
 * "any", alone.  In a file damaged, or written by hand, "any" beside others
 * would allow every site.
 */

static bool perm_hosts_kept(FAR const char *hosts)
{
  char one[PERM_HOST_MAX];
  size_t len;

  if (strcmp(hosts, PERM_ANY) == 0)
    {
      return true;
    }

  for (; ; hosts += len + 1)
    {
      len = strcspn(hosts, ",");
      if (len >= sizeof(one))
        {
          return false;
        }

      memcpy(one, hosts, len);
      one[len] = '\0';
      if (!manifest_good_host(one))
        {
          return false;
        }

      if (hosts[len] == '\0')
        {
          return true;
        }
    }
}

static void perm_line(FAR struct perm_s *p, FAR char *line, FAR int *n)
{
  FAR struct perm_app_s *a;
  FAR char *space = strchr(line, ' ');
  FAR char *hosts;
  size_t letters;
  int k;

  if (space == NULL)
    {
      return;                     /* Not one of ours: dropped */
    }

  letters = strspn(space + 1, "-yn");
  hosts   = space + 1 + letters;
  if (letters == 0 || (*hosts != '\0' && *hosts != ' '))
    {
      return;
    }

  *space = '\0';
  if (!manifest_good_id(line) || perm_find(p, line) != NULL)
    {
      return;
    }

  a = &p->apps[(*n)++];
  strlcpy(a->app, line, sizeof(a->app));
  for (k = 0; k < PERM_KINDS; k++)
    {
      a->answer[k] = k < (int)letters ? perm_unletter(space[1 + k]) :
                                        PERM_ASK;
    }

  /* No memory for the hosts, or not hosts: none known, and it is asked
   * about again
   */

  if (*hosts == ' ' && perm_hosts_kept(hosts + 1))
    {
      a->hosts = strdup(hosts + 1);
    }

  perm_tidy(a);
}

static void perm_load(FAR struct perm_s *p)
{
  FAR char *line = malloc(PERM_LINE_MAX);
  FAR char *end;
  FAR FILE *f;
  bool rest = false;
  bool cut;
  int n = 0;

  f = line != NULL ? fopen(p->path, "r") : NULL;
  while (f != NULL && n < PERM_APPS &&
         fgets(line, PERM_LINE_MAX, f) != NULL)
    {
      /* A line longer than any of ours is dropped, whole: its rest, read
       * next, is not a line of its own
       */

      cut  = rest;
      end  = strchr(line, '\n');
      rest = end == NULL;
      if (!cut && !rest)
        {
          *end = '\0';
          perm_line(p, line, &n);
        }
    }

  if (f != NULL)
    {
      fclose(f);                  /* None yet: nothing asked */
    }

  free(line);
}

static int perm_save(FAR struct perm_s *p)
{
  FAR struct perm_app_s *a;
  FAR char *buf;
  size_t size = 1;
  size_t len = 0;
  int ret;
  int i;
  int k;

  if (p->path == NULL)
    {
      return 0;
    }

  for (i = 0; i < PERM_APPS; i++)
    {
      a     = &p->apps[i];
      size += sizeof(a->app) + PERM_KINDS + 2;
      size += a->hosts != NULL ? strlen(a->hosts) + 1 : 0;
    }

  buf = malloc(size);
  if (buf == NULL)
    {
      return -ENOMEM;
    }

  for (i = 0; i < PERM_APPS; i++)
    {
      a = &p->apps[i];
      for (k = 0; k < PERM_KINDS && a->answer[k] == PERM_ASK; k++)
        {
        }

      if (a->app[0] == '\0' || k == PERM_KINDS)
        {
          continue;               /* Free, or only sent away */
        }

      len += snprintf(buf + len, size - len, "%s ", a->app);
      for (k = 0; k < PERM_KINDS; k++)
        {
          buf[len++] = perm_letter(a->answer[k]);
        }

      if (a->hosts != NULL)
        {
          len += snprintf(buf + len, size - len, " %s", a->hosts);
        }

      buf[len++] = '\n';
    }

  /* A few hundred bytes, on the loop, as the font's choice is written:
   * once for each answer the owner gives
   */

  ret = pnut_file_replace(p->path, buf, len);
  free(buf);
  return ret;
}

/* Whether a host is one of those kept with an Allow, or under one (a
 * domain covers the names under it): "any" only if any was allowed
 */

static bool perm_covers(FAR const char *kept, FAR const char *host)
{
  char one[PERM_HOST_MAX];
  FAR const char *hosts = one;
  size_t len;

  while (kept != NULL && *kept != '\0')
    {
      len = strcspn(kept, ",");
      if (len < sizeof(one))      /* A longer one is none of ours */
        {
          memcpy(one, kept, len);
          one[len] = '\0';
          if (pnut_http_host_allowed(&hosts, 1, host))
            {
              return true;
            }
        }

      kept += len;
      kept += *kept == ',';
    }

  return false;
}

/* The hosts an Allow kept does not cover put first, those an update of the
 * app added, since the question is about them (RFC 0015); the rest in the
 * manifest's order, and all of them with no Allow kept
 */

static void perm_added_first(FAR const char *kept,
                             FAR pnut_app_internet_t *net)
{
  char host[PERM_HOST_MAX];
  pb_size_t added = 0;
  pb_size_t i;

  for (i = 0; i < net->hosts_count; i++)
    {
      if (!perm_covers(kept, net->hosts[i]))
        {
          strlcpy(host, net->hosts[i], sizeof(host));
          memmove(net->hosts[added + 1], net->hosts[added],
                  (i - added) * sizeof(net->hosts[0]));
          strlcpy(net->hosts[added++], host, sizeof(net->hosts[0]));
        }
    }
}

static void perm_tell(FAR struct perm_s *p, FAR const char *app, int kind,
                      int answer)
{
  if (p->ui->host_open)
    {
      host_permitted(&p->ui->host, app, kind, answer);
    }
}

/* A slot for one more app: a free one; or, with none left, that of an app
 * only sent away with Back, which may then be asked again too soon; or
 * that of one with no manifest any more, which cannot ask; NULL when
 * there is none
 */

static FAR struct perm_app_s *perm_slot(FAR struct perm_s *p)
{
  FAR struct perm_app_s *a;
  struct manifest_s m;
  int i;
  int k;

  for (i = 0; i < PERM_APPS; i++)
    {
      if (p->apps[i].app[0] == '\0')
        {
          return &p->apps[i];
        }
    }

  for (i = 0; i < PERM_APPS; i++)
    {
      a = &p->apps[i];
      for (k = 0; k < PERM_KINDS && a->answer[k] == PERM_ASK; k++)
        {
        }

      if (k == PERM_KINDS)
        {
          return a;
        }
    }

  for (i = 0; p->ui->config.apps != NULL && i < PERM_APPS; i++)
    {
      if (manifest_load(p->ui->config.apps, p->apps[i].app, &m) == -ENOENT)
        {
          return &p->apps[i];
        }
    }

  return NULL;
}

/* An app's slot, a new one if it has none; NULL when there is none */

static FAR struct perm_app_s *perm_make(FAR struct perm_s *p,
                                        FAR const char *app)
{
  FAR struct perm_app_s *a = perm_find(p, app);

  if (a == NULL && p->apps != NULL)
    {
      a = perm_slot(p);
      if (a != NULL)
        {
          free(a->hosts);
          memset(a, 0, sizeof(*a));
          strlcpy(a->app, app, sizeof(a->app));
        }
    }

  return a;
}

static void perm_drop(FAR struct perm_s *p, int i)
{
  p->npending--;
  memmove(&p->pending[i], &p->pending[i + 1],
          (p->npending - i) * sizeof(p->pending[0]));
}

static void perm_try(FAR struct perm_s *p);

static void perm_later_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct perm_s *p = arg;

  p->later = NULL;
  perm_try(p);
}

/* The sheet's ask put back first, to be asked again */

static void perm_requeue(FAR struct perm_s *p,
                         FAR const struct perm_ask_s *a)
{
  if (p->npending == PERM_PENDING)
    {
      p->npending--;              /* The newest waiting goes */
    }

  memmove(&p->pending[1], &p->pending[0],
          p->npending * sizeof(p->pending[0]));
  p->pending[0] = *a;
  p->npending++;
}

/* Answered: kept and written, the app told; an app gone meanwhile
 * (perm_gone()) has nothing kept
 */

static void perm_chosen(FAR struct screen_s *s, int index)
{
  FAR struct perm_s *p = &s->ui->perm;
  struct perm_ask_s a = p->asking;
  int ret;

  p->sheet = false;
  p->asking.app = NULL;
  if (a.app != NULL)
    {
      pnut_log(&s->ui->module, PNUT_LOG_INFO, "app %s %s permission %d",
               a.app->id, index == 0 ? "allowed" : "denied", a.kind);
      ret = perm_set(p, a.app->id, a.kind,
                     index == 0 ? PERM_ALLOWED : PERM_DENIED,
                     p->words.list);
      if (ret < 0)
        {
          pnut_log(&s->ui->module, PNUT_LOG_WARNING,
                   "Permission not kept: %d", ret);
        }
    }

  perm_later(p);
}

/* Closed unanswered: by the owner's Back, nothing kept and the app told,
 * and not asked again until they next open it; by a change of screen,
 * asked again over the app's screen once it is on top
 */

static void perm_closed(FAR struct screen_s *s, bool back)
{
  FAR struct perm_s *p = &s->ui->perm;
  struct perm_ask_s a = p->asking;

  p->sheet = false;
  p->asking.app = NULL;
  if (a.app != NULL && back)
    {
      perm_sent_away(p, a.app->id, a.kind);
      perm_tell(p, a.app->id, a.kind, PERM_ASK);
    }
  else if (a.app != NULL)
    {
      perm_requeue(p, &a);
    }

  perm_later(p);
}

/* The first ask whose app's screen is on top, put first; -1 for none */

static int perm_ready(FAR struct perm_s *p)
{
  FAR struct host_app_s *app;
  struct perm_ask_s a;
  int i;

  app = p->ui->host_open ? host_app(&p->ui->host) : NULL;
  if (app == NULL || !app->connected || !app->shown || app->hidden)
    {
      return -1;
    }

  for (i = 0; i < p->npending; i++)
    {
      if (p->pending[i].app == app)
        {
          a = p->pending[i];
          memmove(&p->pending[1], &p->pending[0], i * sizeof(a));
          p->pending[0] = a;
          return 0;
        }
    }

  return -1;
}

static void perm_try(FAR struct perm_s *p)
{
  FAR struct screen_s *s = ui_top(p->ui);
  struct perm_ask_s a;
  int ret;

  if (p->sheet || p->npending == 0 || s == NULL ||
      (s->typing && !s->idle) || s->cls->full || ui_options_open(p->ui) ||
      ui_over(p->ui) || app_answering(p->ui) || perm_ready(p) < 0)
    {
      return;                     /* Asked once what keeps it back goes */
    }

  a = p->pending[0];
  perm_drop(p, 0);
  ret = perm_sheet(p, s, a.app->id, a.kind, perm_chosen, perm_closed);
  if (ret < 0)
    {
      /* Its manifest gone, or naming it no more: not asked */

      perm_tell(p, a.app->id, a.kind, PERM_ASK);
      perm_later(p);
      return;
    }

  p->asking = a;
  p->sheet  = true;
  pnut_log(&p->ui->module, PNUT_LOG_INFO, "app %s asked permission %d",
           a.app->id, a.kind);
}

/* "Only a.example.com, b.example.org.", the first so many hosts named,
 * each in one piece; the others counted, "and 3 more", under them
 */

static void perm_hosts(FAR struct perm_words_s *w, uint8_t shown)
{
  FAR const char *host = w->list;
  size_t len;
  int i;

  w->shown = shown;
  w->named[0] = '\0';
  for (i = 0; i < shown; i++)
    {
      strlcat(w->named, i > 0 ? ", " : "", sizeof(w->named));
      len = strlen(w->named) + strcspn(host, "\n") + 1;
      strlcat(w->named, host, MIN(len, sizeof(w->named)));
      host += strcspn(host, "\n") + 1;
    }

  snprintf(w->text, sizeof(w->text),
           shown < w->nhosts ? UI_T_NET_SOME : UI_T_NET_ONLY, w->named);
  question_wrap(w->text, sizeof(w->text), false);
  w->more[0] = '\0';
  if (shown < w->nhosts)
    {
      snprintf(w->more, sizeof(w->more), UI_T_NET_MORE(w->nhosts - shown),
               w->nhosts - shown);
    }
}

/* Whether the hosts a manifest names are ones to ask about: each a domain,
 * whose bytes can be nothing else on the sheet or in the file; or "any",
 * alone
 */

static bool perm_hosts_ok(FAR const pnut_app_internet_t *net)
{
  pb_size_t i;

  if (net->hosts_count == 1 && strcmp(net->hosts[0], PERM_ANY) == 0)
    {
      return true;
    }

  for (i = 0; i < net->hosts_count && manifest_good_host(net->hosts[i]); i++)
    {
    }

  return i > 0 && i == net->hosts_count;
}

/* The hosts a manifest names, or that it is any site; then the notice that
 * the connection is not encrypted
 */

static void perm_internet(FAR const pnut_app_internet_t *net,
                          FAR struct perm_words_s *w)
{
  pb_size_t i;

  strlcpy(w->after, UI_T_NET_PLAIN, sizeof(w->after));
  for (i = 0; i < net->hosts_count; i++)
    {
      strlcat(w->list, i > 0 ? "\n" : "", sizeof(w->list));
      strlcat(w->list, net->hosts[i], sizeof(w->list));
    }

  if (strcmp(w->list, PERM_ANY) == 0)
    {
      strlcpy(w->text, UI_T_NET_ANY, sizeof(w->text));
      return;                     /* None to name */
    }

  w->nhosts = net->hosts_count;
  perm_hosts(w, w->nhosts);
}

/* One more of the app's reasons, in its own catalogue */

static void perm_reason(FAR struct perm_words_s *w, FAR const char *app,
                        FAR const char *reason)
{
  if (reason[0] != '\0' && w->nreasons < PERM_REASONS)
    {
      app_text(ui_trd(app, reason), w->reasons[w->nreasons],
               PERM_REASON_MAX);
      w->nreasons++;
    }
}

/* A reason of more than a line cut to one: its first, then a word, or a
 * character of a word alone, given up for an ellipsis at a time
 */

static void perm_cut(FAR char *reason, size_t size)
{
  FAR char *end = strchr(reason, '\n');
  FAR char *p;

  while (end != NULL)
    {
      *end = '\0';
      strlcat(reason, PERM_CUT, size);
      if (question_lines(reason) <= 1)
        {
          return;
        }

      reason[strlen(reason) - strlen(PERM_CUT)] = '\0';
      end = strrchr(reason, ' ');
      if (end == NULL)
        {
          for (p = reason + strlen(reason) - 1;
               p > reason && (*p & 0xc0) == 0x80; p--)
            {
            }

          end = p > reason ? p : NULL;
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int perm_start(FAR struct perm_s *p, FAR struct ui_s *ui,
               FAR const char *path)
{
  memset(p, 0, sizeof(*p));
  p->ui   = ui;
  p->path = path;
  p->apps = calloc(PERM_APPS, sizeof(*p->apps));
  if (p->apps == NULL)
    {
      return -ENOMEM;
    }

  if (path != NULL)
    {
      perm_load(p);
    }

  return 0;
}

void perm_stop(FAR struct perm_s *p)
{
  int i;

  if (p->later != NULL)
    {
      pnut_timer_cancel(p->ui->module.loop, p->later);
      p->later = NULL;
    }

  for (i = 0; p->apps != NULL && i < PERM_APPS; i++)
    {
      free(p->apps[i].hosts);
    }

  free(p->apps);
  p->apps = NULL;
  p->npending = 0;
}

bool perm_names(FAR const pnut_app_manifest_t *m, int kind)
{
  switch (kind)
    {
      case PERM_INTERNET:
        return m->has_internet && m->internet.reasons_count > 0 &&
               perm_hosts_ok(&m->internet);

      case PERM_LOCATION:
        return m->has_location && m->location.approximate_count > 0;

      default:
        return false;
    }
}

int perm_answer(FAR struct perm_s *p, FAR const char *app, int kind)
{
  FAR struct perm_app_s *a = perm_find(p, app);

  return a != NULL && perm_kind_ok(kind) ?
         a->answer[kind - PERM_INTERNET] : PERM_ASK;
}

int perm_stands(FAR struct perm_s *p, FAR const char *app, int kind,
                FAR const pnut_app_manifest_t *m)
{
  FAR struct perm_app_s *a = perm_find(p, app);
  int answer = perm_answer(p, app, kind);
  pb_size_t i;

  for (i = 0; answer == PERM_ALLOWED && kind == PERM_INTERNET &&
              i < m->internet.hosts_count; i++)
    {
      if (!perm_covers(a->hosts, m->internet.hosts[i]))
        {
          return PERM_ASK;
        }
    }

  return answer;
}

int perm_set(FAR struct perm_s *p, FAR const char *app, int kind,
             int answer, FAR const char *hosts)
{
  FAR struct perm_app_s *a;
  FAR char *end;
  int ret = 0;
  int i;

  if (!perm_kind_ok(kind) || p->apps == NULL || !manifest_good_id(app))
    {
      return -EINVAL;
    }

  a = perm_make(p, app);
  if (a == NULL)
    {
      ret = -ENOSPC;
    }
  else
    {
      a->answer[kind - PERM_INTERNET] = answer;
      a->away &= ~PERM_BIT(kind);

      /* An Allow of the internet is for the hosts its sheet had; with no
       * memory for them none is known, and it is asked again
       */

      if (kind == PERM_INTERNET)
        {
          free(a->hosts);
          a->hosts = answer == PERM_ALLOWED && hosts != NULL ?
                     strdup(hosts) : NULL;
          end = a->hosts;
          while (end != NULL && (end = strchr(end, '\n')) != NULL)
            {
              *end = ',';
            }
        }

      perm_tidy(a);
      ret = perm_save(p);         /* Not written: kept for this run */
    }

  /* Answered in Settings while its ask waited: no sheet for it */

  for (i = p->npending; answer != PERM_ASK && i-- > 0; )
    {
      if (p->pending[i].kind == kind &&
          strcmp(p->pending[i].app->id, app) == 0)
        {
          perm_drop(p, i);
        }
    }

  perm_tell(p, app, kind, answer);
  return ret;
}

int perm_ask(FAR struct perm_s *p, FAR struct host_app_s *app, int kind,
             FAR pnut_ui_ask_reply_t *out)
{
  FAR pnut_app_manifest_t *m = malloc(sizeof(*m));
  int ret;
  int i;

  memset(out, 0, sizeof(*out));
  ret = m == NULL ? -ENOMEM : p->ui->config.apps == NULL ? -ENOENT :
        manifest_decode(p->ui->config.apps, app->id, m);
  if (ret == 0 && !perm_names(m, kind))
    {
      ret = -ENOENT;
    }

  if (ret == 0)
    {
      out->answer = perm_stands(p, app->id, kind, m);
    }

  free(m);
  if (ret < 0 || out->answer != PERM_ASK)
    {
      return ret;
    }

  /* On the screen now, or asked already: the one sheet */

  out->coming = p->sheet && p->asking.kind == kind && p->asking.app == app;
  for (i = 0; i < p->npending; i++)
    {
      out->coming |= p->pending[i].kind == kind && p->pending[i].app == app;
    }

  if (out->coming || app->state != HOST_OPEN ||
      p->npending == PERM_PENDING || perm_away(p, app->id, kind))
    {
      return 0;
    }

  p->pending[p->npending].app  = app;
  p->pending[p->npending].kind = kind;
  p->npending++;
  out->coming = true;
  perm_later(p);
  return 0;
}

void perm_sent_away(FAR struct perm_s *p, FAR const char *app, int kind)
{
  FAR struct perm_app_s *a = manifest_good_id(app) ? perm_make(p, app) :
                                                     NULL;

  if (a != NULL)
    {
      a->away |= PERM_BIT(kind);
    }
}

bool perm_away(FAR struct perm_s *p, FAR const char *app, int kind)
{
  FAR struct perm_app_s *a = perm_find(p, app);

  return a != NULL && (a->away & PERM_BIT(kind)) != 0;
}

void perm_opened(FAR struct perm_s *p, FAR const char *app)
{
  FAR struct perm_app_s *a = perm_find(p, app);

  if (a != NULL)
    {
      a->away = 0;
      perm_tidy(a);
    }
}

void perm_later(FAR struct perm_s *p)
{
  if (p->later == NULL && p->npending > 0 && !p->sheet)
    {
      pnut_timer_start(p->ui->module.loop, 1, 0, perm_later_due, p,
                       &p->later);
    }
}

void perm_gone(FAR struct perm_s *p, FAR const struct host_app_s *app)
{
  int i = p->npending;

  while (i-- > 0)
    {
      if (p->pending[i].app == app)
        {
          perm_drop(p, i);
        }
    }

  /* Its sheet, if still up, answers nothing: it goes with its screen */

  if (p->asking.app == app)
    {
      p->asking.app = NULL;
    }
}

int perm_sheet(FAR struct perm_s *p, FAR struct screen_s *s,
               FAR const char *app, int kind,
               CODE void (*chosen)(FAR struct screen_s *s, int index),
               CODE void (*closed)(FAR struct screen_s *s, bool back))
{
  FAR pnut_app_manifest_t *m = malloc(sizeof(*m));
  FAR struct perm_app_s *a = perm_find(p, app);
  FAR const char *items[3];
  struct ui_question_s q;
  uint8_t count = 0;
  int ret;

  ret = m == NULL ? -ENOMEM : p->ui->config.apps == NULL ? -ENOENT :
        manifest_decode(p->ui->config.apps, app, m);
  if (ret < 0 && m != NULL && kind == PERM_NOTIFY)
    {
      memset(m, 0, sizeof(*m));   /* Its id, and no reason */
      ret = 0;
    }

  if (ret == 0)
    {
      if (kind == PERM_INTERNET)
        {
          perm_added_first(a != NULL ? a->hosts : NULL, &m->internet);
        }

      ret = perm_words(m, app, kind, &p->words);
    }

  free(m);

  /* Y, U and N: never a steering letter (RFC 0037), Q being Back, nor H,
   * which lists the hosts
   */

  if (ret == 0)
    {
      items[count++] = UI_T_ALLOW;
      if (kind == PERM_NOTIFY)
        {
          items[count++] = UI_T_ALLOW_QUIETLY;
        }

      items[count++] = UI_T_DONT_ALLOW;
      perm_question(&p->words, count, &q);
      ret = ui_options_asked(s, &q, items, count == 3 ? "yun" : "yn", count,
                             chosen, closed);
    }

  if (ret < 0)
    {
      pnut_log(&p->ui->module, PNUT_LOG_WARNING,
               "app %s: no sheet for permission %d: %d", app, kind, ret);
    }

  return ret;
}

int perm_words(FAR const pnut_app_manifest_t *m, FAR const char *app,
               int kind, FAR struct perm_words_s *w)
{
  FAR const char *title;
  char name[UI_TEXT_MAX];
  pb_size_t i;

  if (kind != PERM_NOTIFY && !perm_names(m, kind))
    {
      return -ENOENT;
    }

  memset(w, 0, sizeof(*w));
  switch (kind)
    {
      case PERM_INTERNET:
        title = UI_T_NET_FOR;
        for (i = 0; i < m->internet.reasons_count; i++)
          {
            perm_reason(w, app, m->internet.reasons[i]);
          }

        perm_internet(&m->internet, w);
        break;

      case PERM_LOCATION:
        title = UI_T_LOC_FOR;
        for (i = 0; i < m->location.approximate_count; i++)
          {
            perm_reason(w, app, m->location.approximate[i]);
          }

        strlcpy(w->text, UI_T_LOC_ROUGH, sizeof(w->text));
        break;

      default:
        for (i = 0; m->has_notifications &&
                    i < m->notifications.reasons_count; i++)
          {
            perm_reason(w, app, m->notifications.reasons[i]);
          }

        title = w->nreasons > 0 ? UI_T_NOTIFY_FOR : UI_T_NOTIFY_WANTS;
        strlcpy(w->text, UI_T_PERM_LATER, sizeof(w->text));
        break;
    }

  app_name(m->name[0] != '\0' ? m->name : app, name, sizeof(name));
  snprintf(w->title, sizeof(w->title), title, name);
  return perm_fit(w, kind == PERM_NOTIFY ? 3 : 2);
}

int perm_fit(FAR struct perm_words_s *w, uint8_t count)
{
  struct ui_question_s q;
  int i;

  question_wrap(w->text, sizeof(w->text), false);
  question_wrap(w->after, sizeof(w->after), false);
  for (i = 0; i < w->nreasons; i++)
    {
      question_wrap(w->reasons[i], PERM_REASON_MAX, true);
    }

  /* Measured as drawn */

  perm_question(w, count, &q);
  for (i = w->nreasons - 1;
       i >= 0 && question_top(&q, count) < UI_QUESTION_TOP; i--)
    {
      perm_cut(w->reasons[i], PERM_REASON_MAX);
    }

  while (w->nreasons > 1 && question_top(&q, count) < UI_QUESTION_TOP)
    {
      w->nreasons--;
      perm_question(w, count, &q);
    }

  while (w->shown > 1 && question_top(&q, count) < UI_QUESTION_TOP)
    {
      perm_hosts(w, w->shown - 1);
      perm_question(w, count, &q);
    }

  return question_top(&q, count) < UI_QUESTION_TOP ? -E2BIG : 0;
}

void perm_question(FAR const struct perm_words_s *w, uint8_t count,
                   FAR struct ui_question_s *q)
{
  int i;

  memset(q, 0, sizeof(*q));
  q->heading    = UI_T_PERMISSION_HEAD;
  q->title      = w->title;
  q->text       = w->text;
  q->more       = w->more[0] != '\0' ? w->more : NULL;
  q->after      = w->after[0] != '\0' ? w->after : NULL;
  q->list_title = UI_T_NET_THESE;
  q->list       = w->list;
  q->by_hand    = (1u << (count - 1)) - 1;
  for (i = 0; i < w->nreasons && i < UI_REASONS; i++)
    {
      q->reasons[i] = w->reasons[i];
    }
}
