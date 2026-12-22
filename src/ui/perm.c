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
 * owner types, nor over options or a screen of layer 5.  An app asks with
 * the Ask method before it first needs one (host.c); the sheet comes over
 * its own screen, only while that screen is on top, and names what the
 * app's manifest gives: its name, its reason, its hosts.  The owner's
 * answers are the system UI's own, kept in a file as the font's choice
 * is: Allow and Don't allow are kept until Settings changes them; Back
 * keeps nothing, and the app asks again when it next needs it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/file.h>
#include <pnut/log.h>

#include "apptpl.h"
#include "blocks.h"
#include "host.h"
#include "perm.h"
#include "text.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A line of the file: the app's id, a space, a letter for each kind */

#define PERM_LINE     (MANIFEST_ID_MAX + 1 + PERM_KINDS + 1)
#define PERM_FILE_MAX (PERM_APPS * PERM_LINE)

#define PERM_CUT      "\xe2\x80\xa6"   /* An ellipsis: a reason cut */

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

/* The file: a line per app with an answer, "<id> <internet><location>",
 * each "-" (not asked), "y" or "n"
 */

static char perm_letter(uint8_t answer)
{
  return answer == PERM_ALLOWED ? 'y' : answer == PERM_DENIED ? 'n' : '-';
}

static uint8_t perm_unletter(char c)
{
  return c == 'y' ? PERM_ALLOWED : c == 'n' ? PERM_DENIED : PERM_ASK;
}

static void perm_load(FAR struct perm_s *p)
{
  char line[PERM_LINE + 2];
  FAR struct perm_app_s *a;
  FAR char *space;
  FAR FILE *f;
  int n = 0;
  int k;

  f = fopen(p->path, "r");
  if (f == NULL)
    {
      return;                     /* None yet: nothing asked */
    }

  while (n < PERM_APPS && fgets(line, sizeof(line), f) != NULL)
    {
      line[strcspn(line, "\n")] = '\0';
      space = strchr(line, ' ');
      if (space == NULL || strlen(space + 1) != PERM_KINDS)
        {
          continue;               /* Not one of ours: dropped */
        }

      *space = '\0';
      if (!manifest_good_id(line) || perm_find(p, line) != NULL)
        {
          continue;
        }

      a = &p->apps[n++];
      strlcpy(a->app, line, sizeof(a->app));
      for (k = 0; k < PERM_KINDS; k++)
        {
          a->answer[k] = perm_unletter(space[1 + k]);
        }
    }

  fclose(f);
}

static int perm_save(FAR struct perm_s *p)
{
  FAR char *buf;
  size_t len = 0;
  int ret;
  int i;
  int k;

  if (p->path == NULL)
    {
      return 0;
    }

  buf = malloc(PERM_FILE_MAX + 1);
  if (buf == NULL)
    {
      return -ENOMEM;
    }

  for (i = 0; i < PERM_APPS; i++)
    {
      if (p->apps[i].app[0] == '\0')
        {
          continue;
        }

      len += snprintf(buf + len, PERM_FILE_MAX + 1 - len, "%s ",
                      p->apps[i].app);
      for (k = 0; k < PERM_KINDS; k++)
        {
          buf[len++] = perm_letter(p->apps[i].answer[k]);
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

static void perm_tell(FAR struct perm_s *p, FAR const char *app, int kind,
                      int answer)
{
  if (p->ui->host_open)
    {
      host_permitted(&p->ui->host, app, kind, answer);
    }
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
  p->asking.app[0] = '\0';
  if (a.app[0] != '\0')
    {
      pnut_log(&s->ui->module, PNUT_LOG_INFO, "app %s %s permission %d",
               a.app, index == 0 ? "allowed" : "denied", a.kind);
      ret = perm_set(p, a.app, a.kind,
                     index == 0 ? PERM_ALLOWED : PERM_DENIED);
      if (ret < 0)
        {
          pnut_log(&s->ui->module, PNUT_LOG_WARNING,
                   "Permission not kept: %d", ret);
        }
    }

  perm_later(p);
}

/* Closed unanswered: by the owner's Back, nothing kept and the app told,
 * which asks again when it next needs it; by a change of screen, asked
 * again over the app's screen once it is on top
 */

static void perm_closed(FAR struct screen_s *s, bool back)
{
  FAR struct perm_s *p = &s->ui->perm;
  struct perm_ask_s a = p->asking;

  p->sheet = false;
  p->asking.app[0] = '\0';
  if (a.app[0] != '\0' && back)
    {
      perm_tell(p, a.app, a.kind, PERM_ASK);
    }
  else if (a.app[0] != '\0')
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
      if (strcmp(p->pending[i].app, app->id) == 0)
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
  FAR pnut_app_manifest_t *m;
  FAR const char *items[2];
  struct perm_ask_s a;
  int ret;

  if (p->sheet || p->npending == 0 || s == NULL || s->typing ||
      s->cls->full || ui_options_open(p->ui) || ui_over(p->ui) ||
      perm_ready(p) < 0)
    {
      return;                     /* Asked once what keeps it back goes */
    }

  a = p->pending[0];
  m = malloc(sizeof(*m));
  ret = m == NULL ? -ENOMEM :
        manifest_decode(p->ui->config.apps, a.app, m);
  if (ret == 0)
    {
      ret = perm_sheet_text(m, a.kind, p->title, sizeof(p->title), p->text,
                            sizeof(p->text));
    }

  free(m);
  if (ret < 0)
    {
      /* Its manifest gone, or naming it no more: not asked */

      pnut_log(&p->ui->module, PNUT_LOG_WARNING,
               "app %s: no sheet for permission %d: %d", a.app, a.kind,
               ret);
      perm_drop(p, 0);
      perm_tell(p, a.app, a.kind, PERM_ASK);
      perm_later(p);
      return;
    }

  /* Y and N: never a steering letter (RFC 0037), Q being Back */

  items[0] = UI_T_ALLOW;
  items[1] = UI_T_DONT_ALLOW;
  perm_drop(p, 0);
  p->asking = a;
  p->sheet  = true;
  if (ui_options_asked(s, UI_T_PERMISSION_HEAD, p->title, p->text, items,
                       "yn", 2, perm_chosen, perm_closed) < 0)
    {
      p->sheet = false;
      p->asking.app[0] = '\0';
      perm_requeue(p, &a);
      return;
    }

  pnut_log(&p->ui->module, PNUT_LOG_INFO, "app %s asked permission %d",
           a.app, a.kind);
}

/* "Only a.example.com, b.example.org and 3 more.", then the notice that
 * the connection is not encrypted: the first shown hosts named, each in
 * one piece, the rest counted
 */

static void perm_hosts(FAR const pnut_app_internet_t *net, pb_size_t shown,
                       FAR char *buf, size_t size)
{
  char hosts[PERM_TEXT_MAX];
  char host[UI_TEXT_MAX];
  pb_size_t i;

  hosts[0] = '\0';
  for (i = 0; i < shown; i++)
    {
      if (i > 0)
        {
          strlcat(hosts, ", ", sizeof(hosts));
        }

      strlcat(hosts, app_text(net->hosts[i], host, sizeof(host)),
              sizeof(hosts));
    }

  if (shown < net->hosts_count)
    {
      snprintf(buf, size, UI_T_NET_MORE(net->hosts_count - shown), hosts,
               (unsigned int)(net->hosts_count - shown));
    }
  else
    {
      snprintf(buf, size, UI_T_NET_ONLY, hosts);
    }

  ui_options_asked_wrap(buf);
  strlcat(buf, "\n", size);
  strlcat(buf, UI_T_NET_PLAIN, size);
}

/* A reason's last word, or its last character, given up for an ellipsis;
 * one of the ellipsis alone, empty
 */

static void perm_cut(FAR char *reason, size_t size)
{
  FAR char *end = reason + strlen(reason);
  FAR char *p;

  if (end - reason >= 3 && strcmp(end - 3, PERM_CUT) == 0)
    {
      end -= 3;
      *end = '\0';
    }

  p = strrchr(reason, ' ');
  if (p == NULL && end > reason)
    {
      for (p = end - 1; p > reason && (*p & 0xc0) == 0x80; p--)
        {
        }
    }

  if (p == NULL || p == reason)
    {
      reason[0] = '\0';
      return;
    }

  *p = '\0';
  strlcat(reason, PERM_CUT, size);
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
  if (p->later != NULL)
    {
      pnut_timer_cancel(p->ui->module.loop, p->later);
      p->later = NULL;
    }

  free(p->apps);
  p->apps = NULL;
  p->npending = 0;
}

bool perm_named(FAR struct ui_s *ui, FAR const char *app, int kind)
{
  FAR pnut_app_manifest_t *m;
  bool named = false;

  if (ui->config.apps == NULL || !perm_kind_ok(kind))
    {
      return false;
    }

  m = malloc(sizeof(*m));
  if (m != NULL && manifest_decode(ui->config.apps, app, m) == 0)
    {
      named = kind == PERM_INTERNET ?
              m->has_internet && m->internet.hosts_count > 0 :
              m->has_location && m->location.approximate[0] != '\0';
    }

  free(m);
  return named;
}

int perm_answer(FAR struct perm_s *p, FAR const char *app, int kind)
{
  FAR struct perm_app_s *a = perm_find(p, app);

  return a != NULL && perm_kind_ok(kind) ?
         a->answer[kind - PERM_INTERNET] : PERM_ASK;
}

int perm_set(FAR struct perm_s *p, FAR const char *app, int kind,
             int answer)
{
  FAR struct perm_app_s *a;
  int ret = 0;
  int i;
  int k;

  if (!perm_kind_ok(kind) || p->apps == NULL || !manifest_good_id(app))
    {
      return -EINVAL;
    }

  a = perm_find(p, app);
  for (i = 0; a == NULL && i < PERM_APPS; i++)
    {
      if (p->apps[i].app[0] == '\0')
        {
          a = &p->apps[i];
          memset(a, 0, sizeof(*a));
          strlcpy(a->app, app, sizeof(a->app));
        }
    }

  if (a == NULL)
    {
      ret = -ENOSPC;
    }
  else
    {
      a->answer[kind - PERM_INTERNET] = answer;

      /* An app with nothing answered gives its slot back */

      for (k = 0; k < PERM_KINDS && a->answer[k] == PERM_ASK; k++)
        {
        }

      if (k == PERM_KINDS)
        {
          a->app[0] = '\0';
        }

      ret = perm_save(p);         /* Not written: kept for this run */
    }

  /* Answered in Settings while its ask waited: no sheet for it */

  for (i = p->npending; answer != PERM_ASK && i-- > 0; )
    {
      if (p->pending[i].kind == kind && strcmp(p->pending[i].app, app) == 0)
        {
          perm_drop(p, i);
        }
    }

  perm_tell(p, app, kind, answer);
  return ret;
}

int perm_ask(FAR struct perm_s *p, FAR const char *app, int kind,
             bool open)
{
  int answer = perm_answer(p, app, kind);
  int i;

  if (answer != PERM_ASK || !open)
    {
      return answer;
    }

  if (p->sheet && p->asking.kind == kind &&
      strcmp(p->asking.app, app) == 0)
    {
      return PERM_ASK;            /* On the screen now */
    }

  for (i = 0; i < p->npending; i++)
    {
      if (p->pending[i].kind == kind && strcmp(p->pending[i].app, app) == 0)
        {
          return PERM_ASK;        /* Asked already: the one sheet */
        }
    }

  if (p->npending == PERM_PENDING)
    {
      perm_drop(p, 0);            /* The oldest waiting goes */
    }

  strlcpy(p->pending[p->npending].app, app, sizeof(p->pending[0].app));
  p->pending[p->npending].kind = kind;
  p->npending++;
  perm_later(p);
  return PERM_ASK;
}

void perm_later(FAR struct perm_s *p)
{
  if (p->later == NULL && p->npending > 0 && !p->sheet)
    {
      pnut_timer_start(p->ui->module.loop, 1, 0, perm_later_due, p,
                       &p->later);
    }
}

void perm_gone(FAR struct perm_s *p, FAR const char *app)
{
  int i = p->npending;

  while (i-- > 0)
    {
      if (strcmp(p->pending[i].app, app) == 0)
        {
          perm_drop(p, i);
        }
    }

  /* Its sheet, if still up, answers nothing: it goes with its screen */

  if (strcmp(p->asking.app, app) == 0)
    {
      p->asking.app[0] = '\0';
    }
}

int perm_sheet_text(FAR const pnut_app_manifest_t *m, int kind,
                    FAR char *title, size_t tsize, FAR char *text,
                    size_t size)
{
  char name[UI_TEXT_MAX];
  char reason[UI_TEXT_MAX];
  char what[PERM_TEXT_MAX];
  pb_size_t hosts = 0;            /* The hosts named; 0: none to cut */
  pb_size_t i;

  app_name(m->name, name, sizeof(name));
  if (kind == PERM_LOCATION)
    {
      if (!m->has_location || m->location.approximate[0] == '\0')
        {
          return -ENOENT;
        }

      snprintf(title, tsize, UI_T_LOC_WANTS, name);
      app_text(m->location.approximate, reason, sizeof(reason));
      strlcpy(what, UI_T_LOC_ROUGH, sizeof(what));
    }
  else if (kind == PERM_INTERNET && m->has_internet &&
           m->internet.hosts_count > 0)
    {
      snprintf(title, tsize, UI_T_NET_WANTS, name);
      app_text(m->internet.reason, reason, sizeof(reason));

      /* "any" covers every host: none is named */

      hosts = m->internet.hosts_count;
      for (i = 0; i < m->internet.hosts_count; i++)
        {
          if (strcmp(m->internet.hosts[i], "any") == 0)
            {
              hosts = 0;
            }
        }

      if (hosts > 0)
        {
          perm_hosts(&m->internet, hosts, what, sizeof(what));
        }
      else
        {
          snprintf(what, sizeof(what), "%s\n%s", UI_T_NET_ANY,
                   UI_T_NET_PLAIN);
        }
    }
  else
    {
      return -ENOENT;
    }

  /* Too tall for the screen, measured as drawn: fewer hosts named, one at
   * least; then the app's reason, its own words, cut.  What the system
   * says is always whole.
   */

  for (; ; )
    {
      snprintf(text, size, "%s%s%s", reason, reason[0] != '\0' ? "\n" : "",
               what);
      if (ui_options_asked_top(UI_T_PERMISSION_HEAD, title, text, 2) >=
          BLOCK_HEADER_H)
        {
          return 0;
        }

      if (hosts > 1)
        {
          perm_hosts(&m->internet, --hosts, what, sizeof(what));
        }
      else if (reason[0] != '\0')
        {
          perm_cut(reason, sizeof(reason));
        }
      else
        {
          return 0;               /* A name and a host of the widest
                                   * letters: over the header, on the
                                   * screen whole */
        }
    }
}
