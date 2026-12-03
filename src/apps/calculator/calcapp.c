/****************************************************************************
 * pnut-os/src/apps/calculator/calcapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Calculator app (RFC 0037; the canvas's CA1, Tools-Spec's rules),
 * org.pnut.calculator: one screen, a Readout.  The sum is typed in the
 * system UI's line, letter keys typing what is printed on them, the touch
 * row the brackets, percent and the operators.  Echoed as it is typed, the
 * large line shows what it comes to ("= 15,9333333333") once it holds an
 * operator and is whole; Enter calculates it (calc.c): the sum and its
 * result go up into the history, the result stays in the line for the next
 * sum.  A sum that gives no result leaves the large line empty and says
 * why under it, the sum kept to fix.  The history lives in memory: kept
 * with the line in the resume token while the app is behind, gone once
 * the owner backs out of it.  Sums are never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>

#include "calcapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALCAPP_CREDIT    8
#define CALCAPP_TIMEOUT   5000
#define CALCAPP_LEVEL     4       /* Readout: catalogue level 4 */

/* What the line takes from the letter keys' printed symbols; *, / and -
 * come as the touch row's times, divide and minus signs (their keys'
 * printed), % from the touch row alone
 */

#define CALCAPP_ACCEPT    "0123456789.,()+"

/* The resume token: its form's version, the line as typed, then the
 * history's lines, newest first, each its sum and its result, every text
 * ending in its NUL, as many as fit
 */

#define CALCAPP_TOKEN     1

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A key of the touch row: its label, the letter key's symbol that types
 * it
 */

struct calcapp_key_s
{
  FAR const char *label;
  FAR const char *printed;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* CA1's touch row, = apart */

static const struct calcapp_key_s g_calcapp_keys[] =
{
  { "(", "" },
  { ")", "" },
  { "%", "" },
  { "\xc3\xb7", "/" },
  { "\xc3\x97", "*" },
  { "\xe2\x88\x92", "-" },
  { "+", "" },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The system UI answered a request: a refusal is logged */

static void calcapp_done(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calcapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void calcapp_left(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calcapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void calcapp_leave(FAR struct calcapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, CALCAPP_TIMEOUT, calcapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void calcapp_show(FAR struct calcapp_s *d)
{
  int ret;

  calcapp_build(d);
  ret = pnut_ui_show(&d->ui, &d->show, CALCAPP_TIMEOUT, calcapp_done, d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "show: %d", ret);
    }
}

/* The Readout replaced (an Update): all but the line, as typed */

static void calcapp_refresh(FAR struct calcapp_s *d)
{
  FAR pnut_ui_update_request_t *in = &d->update;

  memset(in, 0, sizeof(*in));
  in->screen = CALCAPP_SCREEN;
  in->which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  calcapp_readout(d, &in->change.readout);
  if (pnut_ui_update(&d->ui, in, CALCAPP_TIMEOUT, calcapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "update not sent");
    }
}

/* The line replaced: a result carried on into it */

static void calcapp_retype(FAR struct calcapp_s *d)
{
  FAR pnut_ui_update_request_t *in = &d->update;

  memset(in, 0, sizeof(*in));
  in->screen = CALCAPP_SCREEN;
  in->which_change = PNUT_UI_UPDATE_REQUEST_TYPED_TAG;
  strlcpy(in->change.typed, d->typed, sizeof(in->change.typed));
  if (pnut_ui_update(&d->ui, in, CALCAPP_TIMEOUT, calcapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "line not sent");
    }
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the line and the history, the newest lines first, as many as fit
 */

static void calcapp_place(FAR struct calcapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  FAR uint8_t *p = in->token.bytes;
  size_t room = sizeof(in->token.bytes);
  size_t at;
  size_t left;
  size_t right;
  int i;

  memset(in, 0, sizeof(*in));
  p[0] = CALCAPP_TOKEN;
  at = 1 + strlen(d->typed) + 1;
  memcpy(p + 1, d->typed, at - 1);
  for (i = d->nlines - 1; i >= 0; i--)
    {
      left  = strlen(d->lines[i].left) + 1;
      right = strlen(d->lines[i].right) + 1;
      if (at + left + right > room)
        {
          break;
        }

      memcpy(p + at, d->lines[i].left, left);
      memcpy(p + at + left, d->lines[i].right, right);
      at += left + right;
    }

  in->token.size = at;
  if (pnut_ui_resume(&d->ui, in, CALCAPP_TIMEOUT, calcapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* A text of the token at *at into out (size bytes), *at past it: false
 * for one not ended within the token, or too long
 */

static bool calcapp_take(FAR const pnut_ui_welcome_token_t *t,
                         FAR size_t *at, FAR char *out, size_t size)
{
  size_t len;

  if (*at >= t->size)
    {
      return false;
    }

  len = strnlen((FAR const char *)t->bytes + *at, t->size - *at);
  if (len == t->size - *at || len >= size)
    {
      return false;
    }

  memcpy(out, t->bytes + *at, len + 1);
  *at += len + 1;
  return true;
}

/* The place from the resume token: nothing taken from one that does not
 * hold
 */

static void calcapp_unplace(FAR struct calcapp_s *d,
                            FAR const pnut_ui_welcome_token_t *t)
{
  struct calcapp_line_s lines[CALCAPP_LINES];
  char typed[CALCAPP_TYPED];
  size_t at = 1;
  int n = 0;
  int i;

  if (t->size < 2 || t->bytes[0] != CALCAPP_TOKEN ||
      !calcapp_take(t, &at, typed, sizeof(typed)))
    {
      return;
    }

  while (at < t->size && n < CALCAPP_LINES)
    {
      if (!calcapp_take(t, &at, lines[n].left, sizeof(lines[n].left)) ||
          !calcapp_take(t, &at, lines[n].right, sizeof(lines[n].right)))
        {
          return;
        }

      n++;
    }

  strlcpy(d->typed, typed, sizeof(d->typed));
  for (i = 0; i < n; i++)
    {
      d->lines[i] = lines[n - 1 - i];   /* Oldest first again */
    }

  d->nlines = n;
}

/* Whether a sum holds an operator, percent or a bracket: a number alone
 * comes to itself, and the large line says nothing of it
 */

static bool calcapp_has_op(FAR const char *sum)
{
  size_t i;

  for (i = 0; sum[i] != '\0'; i++)
    {
      /* A sign first, or an E's (1,23E+15), is the number's own */

      if ((sum[i] == '+' || sum[i] == '-') &&
          (i == 0 || sum[i - 1] == 'E'))
        {
          continue;
        }

      if (strchr("+-*/%()", sum[i]) != NULL || (uint8_t)sum[i] >= 0x80)
        {
          return true;            /* The times, divide, minus signs */
        }
    }

  return false;
}

/* A sum calculated: one starting with the result carried on into the
 * line by that result's value, not its rounded text (calc.c); the result
 * forgotten once the line no longer starts with it
 */

static int calcapp_eval(FAR struct calcapp_s *d, FAR const char *sum,
                        FAR double *value)
{
  size_t len = calc_carried(sum, d->carried);

  if (len == 0)
    {
      d->carried[0] = '\0';
      return calc_eval(sum, value);
    }

  return calc_eval_first(sum, len, d->carried_value, value);
}

/* The large line for the line as typed: nothing typed, 0; a whole sum,
 * what it comes to; else nothing (being typed)
 */

static void calcapp_preview(FAR struct calcapp_s *d)
{
  char num[CALC_TEXT_MAX];
  double value;

  d->result[0] = '\0';
  if (d->typed[0] == '\0')
    {
      strlcpy(d->result, "0", sizeof(d->result));
    }
  else if (calcapp_has_op(d->typed) &&
           calcapp_eval(d, d->typed, &value) == CALC_OK &&
           calc_format(value, d->sep, num, sizeof(num)) > 0)
    {
      snprintf(d->result, sizeof(d->result), "= %s", num);
    }
}

/* Why a sum gives no result, as the small line says it */

static FAR const char *calcapp_why(int error)
{
  switch (error)
    {
      case CALC_EBRACKET:
        return _("A bracket is missing");

      case CALC_EDIVZERO:
        return _("Can\xe2\x80\x99t divide by 0");

      case CALC_ERANGE:
        return _("Too large");

      case CALC_ELONG:
        return _("Too long");

      default:
        return _("Can\xe2\x80\x99t calculate this");
    }
}

/* Text into out (size bytes) whole characters at a time; cut, its end an
 * ellipsis
 */

static void calcapp_cut(FAR const char *text, FAR char *out, size_t size)
{
  size_t len = strlen(text);
  size_t n;

  if (len < size)
    {
      memcpy(out, text, len + 1);
      return;
    }

  n = size - 4;                   /* Room for the ellipsis and the NUL */
  while (n > 0 && ((uint8_t)text[n] & 0xc0) == 0x80)
    {
      n--;
    }

  memcpy(out, text, n);
  memcpy(out + n, "\xe2\x80\xa6", 4);
}

/* A line of the history, the newest: the oldest goes when it is full */

static void calcapp_add_line(FAR struct calcapp_s *d, FAR const char *left,
                             FAR const char *right)
{
  FAR struct calcapp_line_s *l;

  if (d->nlines == CALCAPP_LINES)
    {
      memmove(&d->lines[0], &d->lines[1],
              (CALCAPP_LINES - 1) * sizeof(d->lines[0]));
      d->nlines--;
    }

  l = &d->lines[d->nlines++];
  calcapp_cut(left, l->left, sizeof(l->left));
  calcapp_cut(right, l->right, sizeof(l->right));
}

/* The line echoed as the owner types: what it comes to, if that changed;
 * the result carried on forgotten once the line no longer starts with it
 * (cleared, or the number edited)
 */

static void calcapp_echo(FAR struct calcapp_s *d, FAR const char *text)
{
  char was[sizeof(d->result)];

  strlcpy(d->typed, text, sizeof(d->typed));
  if (calc_carried(d->typed, d->carried) == 0)
    {
      d->carried[0] = '\0';
    }

  strlcpy(was, d->result, sizeof(was));
  calcapp_preview(d);
  if (d->note[0] != '\0' || strcmp(was, d->result) != 0)
    {
      d->note[0] = '\0';         /* The system UI took it off as typed */
      calcapp_refresh(d);
    }
}

/* Enter: the sum calculated.  Its result shown, the sum and the result
 * up into the history, the result carried on into the line (its value
 * kept, for the next sum); or the large line empty and why under it, the
 * sum kept to fix.
 */

static void calcapp_submit(FAR struct calcapp_s *d, FAR const char *text)
{
  char tidy[CALC_LINE_MAX];
  char num[CALC_TEXT_MAX];
  char right[CALC_TEXT_MAX + 2];
  double value;
  int ret;

  strlcpy(d->typed, text, sizeof(d->typed));
  ret = calcapp_eval(d, text, &value);
  if (ret == CALC_EEMPTY)
    {
      return;                     /* Nothing typed: nothing to do */
    }

  if (ret == CALC_OK)
    {
      ret = calc_format(value, d->sep, num, sizeof(num));
    }

  if (ret < 0)
    {
      d->result[0] = '\0';
      strlcpy(d->note, calcapp_why(ret), sizeof(d->note));
      calcapp_refresh(d);
      return;
    }

  if (calc_tidy(text, d->sep, tidy, sizeof(tidy)) < 0)
    {
      strlcpy(tidy, text, sizeof(tidy));
    }

  snprintf(right, sizeof(right), "= %s", num);
  calcapp_add_line(d, tidy, right);
  strlcpy(d->result, right, sizeof(d->result));
  d->note[0] = '\0';
  strlcpy(d->typed, num, sizeof(d->typed));
  strlcpy(d->carried, num, sizeof(d->carried));
  d->carried_value = value;
  calcapp_refresh(d);
  calcapp_retype(d);
}

/* Clear history?, asked first */

static void calcapp_ask_clear(FAR struct calcapp_s *d)
{
  if (d->nlines == 0)
    {
      return;                     /* Nothing to clear */
    }

  calcapp_build_clear(d);
  d->asking = true;
  if (pnut_ui_show(&d->ui, &d->show, CALCAPP_TIMEOUT, calcapp_done, d) < 0)
    {
      d->asking = false;
      pnut_log(&d->module, PNUT_LOG_WARNING, "confirm not sent");
    }
}

/* The history emptied; the large line kept */

static void calcapp_clear(FAR struct calcapp_s *d)
{
  d->nlines = 0;
  memset(d->lines, 0, sizeof(d->lines));
  calcapp_refresh(d);
}

/* Welcome: the language's separator, the screen */

static void calcapp_welcome(FAR struct calcapp_s *d,
                            FAR const pnut_ui_welcome_t *w)
{
  FAR const char *lang = getenv("LANG");

  if (d->welcomed)
    {
      return;
    }

  /* The language in use, as the loop gave it to gettext; Welcome's until
   * the system UI tells of it there (it says English for now)
   */

  if (lang == NULL || lang[0] == '\0')
    {
      lang = w->languages_count > 0 ? w->languages[0] : NULL;
    }

  calcapp_language(d, lang);
  if (w->reason == PNUT_UI_WELCOME_REASON_RESUMED)
    {
      calcapp_unplace(d, &w->token);
      calcapp_preview(d);
    }

  d->welcomed = true;
  calcapp_show(d);
}

static void calcapp_input(FAR struct calcapp_s *d,
                          FAR const pnut_ui_input_t *in)
{
  if (in->screen == CALCAPP_SHEET)
    {
      if (d->asking && in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
        {
          calcapp_clear(d);
        }

      d->asking = false;
      return;
    }

  if (in->screen != CALCAPP_SCREEN)
    {
      return;
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        calcapp_leave(d);
        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == CALCAPP_OPT_CLEAR)
          {
            calcapp_ask_clear(d);
          }

        break;

      default:
        break;
    }
}

static void calcapp_text(FAR struct calcapp_s *d,
                         FAR const pnut_ui_text_t *t)
{
  if (t->screen != CALCAPP_SCREEN)
    {
      return;
    }

  if (t->live)
    {
      calcapp_echo(d, t->text);
    }
  else
    {
      calcapp_submit(d, t->text);
    }
}

static void calcapp_event(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct calcapp_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        calcapp_welcome(d, &ev->kind.welcome);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        calcapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        calcapp_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:

        /* On top again: its screen shown, as the owner left it (a sheet
         * over it is gone)
         */

        d->asking = false;
        if (d->welcomed)
          {
            calcapp_show(d);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        calcapp_place(d);         /* The line as last echoed */
        break;

      case PNUT_UI_EVENT_STOP_TAG:

        /* Its place given, then it leaves: told to stop, the system UI
         * keeps the token
         */

        calcapp_place(d);
        calcapp_leave(d);
        break;

      default:
        break;
    }
}

static void calcapp_opened(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calcapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void calcapp_ui_state(FAR struct pnut_ui_client_s *client,
                             bool connected, FAR void *arg)
{
  FAR struct calcapp_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected)
    {
      if (d->ui_open)
        {
          pnut_log(&d->module, PNUT_LOG_INFO, "the system UI went");
          pnut_loop_stop(d->module.loop, 0);
        }

      return;
    }

  d->ui_open = true;
  memset(&in, 0, sizeof(in));
  in.level = CALCAPP_LEVEL;
  if (pnut_ui_open(client, &in, CALCAPP_CREDIT, CALCAPP_TIMEOUT,
                   calcapp_opened, calcapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static int calcapp_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct calcapp_s *d = (FAR struct calcapp_s *)module;
  int ret;

  ret = pnut_ui_connect(loop, CALCAPP_UI, calcapp_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  pnut_module_ready(module);
  return 0;
}

static void calcapp_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct calcapp_s *d = (FAR struct calcapp_s *)module;

  pnut_ui_disconnect(&d->ui);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void calcapp_language(FAR struct calcapp_s *d, FAR const char *language)
{
  char code[4];
  size_t i;

  if (language == NULL || language[0] == '\0')
    {
      language = "en";
    }

  /* The language's own code, up to its region: "pl", "en" of "en-GB" */

  for (i = 0; i < sizeof(code) - 1 && isalpha((uint8_t)language[i]); i++)
    {
      code[i] = (char)toupper((uint8_t)language[i]);
    }

  code[i] = '\0';
  d->sep = calc_separator(language);
  snprintf(d->tag, sizeof(d->tag), "%s \xc2\xb7 1%c5", code, d->sep);
}

void calcapp_readout(FAR struct calcapp_s *d, FAR pnut_ui_readout_t *r)
{
  FAR pnut_ui_readout_key_t *k;
  size_t i;

  memset(r, 0, sizeof(*r));
  r->lines_count = d->nlines;
  for (i = 0; i < d->nlines; i++)
    {
      strlcpy(r->lines[i].left, d->lines[i].left, sizeof(r->lines[i].left));
      strlcpy(r->lines[i].right, d->lines[i].right,
              sizeof(r->lines[i].right));
    }

  strlcpy(r->accept, CALCAPP_ACCEPT, sizeof(r->accept));
  r->max = CALC_SUM_MAX;
  r->live = true;
  r->has_result = true;
  strlcpy(r->result, d->result, sizeof(r->result));
  strlcpy(r->note, d->note, sizeof(r->note));

  /* As first opened (no history): how the keys type */

  if (d->nlines == 0)
    {
      strlcpy(r->hint, _("Letter keys type digits \xc2\xb7 Enter is ="),
              sizeof(r->hint));
    }

  for (i = 0; i < sizeof(g_calcapp_keys) / sizeof(g_calcapp_keys[0]); i++)
    {
      k = &r->keys[r->keys_count++];
      strlcpy(k->label, g_calcapp_keys[i].label, sizeof(k->label));
      strlcpy(k->printed, g_calcapp_keys[i].printed, sizeof(k->printed));
    }

  k = &r->keys[r->keys_count++];
  strlcpy(k->label, "=", sizeof(k->label));
  k->enter = true;
  strlcpy(r->tag, d->tag, sizeof(r->tag));
}

void calcapp_build(FAR struct calcapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CALCAPP_SCREEN;
  strlcpy(in->title, _("Calculator"), sizeof(in->title));
  strlcpy(in->middle, "=", sizeof(in->middle));
  in->options_count = 1;
  in->options[0].id = CALCAPP_OPT_CLEAR;
  strlcpy(in->options[0].label, _("Clear history"),
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "h", sizeof(in->options[0].letter));
  in->which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  calcapp_readout(d, &in->content.readout);
  strlcpy(in->content.readout.typed, d->typed,
          sizeof(in->content.readout.typed));
}

void calcapp_build_clear(FAR struct calcapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CALCAPP_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(in->content.confirm.question, _("Clear the history?"),
          sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.confirm, _("Clear"),
          sizeof(in->content.confirm.confirm));
}

void calcapp_init(FAR struct calcapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "calc-app";
  d->module.start = calcapp_start;
  d->module.stop  = calcapp_stop;
  strlcpy(d->result, "0", sizeof(d->result));
  calcapp_language(d, NULL);
}
