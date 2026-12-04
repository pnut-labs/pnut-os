/****************************************************************************
 * pnut-os/src/apps/calculator/calc.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calculator's evaluator: a sum read token by token, and worked out with
 * two stacks (operator precedence), so that a deep sum takes no more
 * stack than a flat one.  A value made by % remembers it until the next
 * operator, for the shop's a + b%.  A result carried on into a sum is put
 * on the stack by its value, and the rest read after it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <float.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "calc.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Tokens */

#define TOK_END      0
#define TOK_NUM      1
#define TOK_ADD      2
#define TOK_SUB      3
#define TOK_MUL      4
#define TOK_DIV      5
#define TOK_PCT      6
#define TOK_OPEN     7
#define TOK_CLOSE    8

/* Operators on the stack: the binary tokens, and these */

#define OP_NEG       9
#define OP_PLUS      10

/* The most a sum of CALC_SUM_MAX characters can hold: a number takes a
 * character, and two numbers an operator between them
 */

#define CALC_VALUES  (CALC_SUM_MAX / 2 + 1)
#define CALC_OPS     (CALC_SUM_MAX + 1)

/* Significant digits of its larger operand that a + or - keeps */

#define CALC_KEPT    15

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct calc_tok_s
{
  uint8_t kind;
  FAR const char *start;          /* A number's text, as typed */
  size_t len;
};

struct calc_stack_s
{
  double vals[CALC_VALUES];
  bool pcts[CALC_VALUES];         /* Made by %, no operator since */
  uint8_t ops[CALC_OPS];
  uint8_t nvals;
  uint8_t nops;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool calc_finite(double v)
{
  return v >= -DBL_MAX && v <= DBL_MAX;
}

static bool calc_digit(char c)
{
  return c >= '0' && c <= '9';
}

static double calc_abs(double v)
{
  return v < 0 ? -v : v;
}

/* A finite number's decimal exponent, as CALC_KEPT digits write it */

static int calc_exp(double v)
{
  char buf[32];
  FAR const char *e;

  snprintf(buf, sizeof(buf), "%.*e", CALC_KEPT - 1, v);
  e = strchr(buf, 'e');
  return e != NULL ? atoi(e + 1) : 0;
}

/* A + or - result, r, kept to CALC_KEPT significant digits of its larger
 * operand, big, and at most CALC_KEPT of its own (NuttX's printf writes
 * no more: DBL_DIG).  The digits under them are binary rounding's, which
 * a sum that cancels would show: 19,99 - 9,99 - 10 gives -1,78E-15, and
 * is 0.
 */

static double calc_keep(double r, double big)
{
  char buf[32];
  int n;

  if (r == 0 || !calc_finite(r))
    {
      return r == 0 ? 0 : r;      /* 0, not -0 */
    }

  n = CALC_KEPT - (calc_exp(big) - calc_exp(r));
  if (n <= 0)
    {
      return 0;
    }

  if (n > CALC_KEPT)
    {
      n = CALC_KEPT;              /* r carried past big: 6 + 6 */
    }

  snprintf(buf, sizeof(buf), "%.*e", n - 1, r);
  return strtod(buf, NULL);
}

/* The characters of a UTF-8 text */

static size_t calc_chars(FAR const char *s)
{
  size_t n = 0;

  for (; *s != '\0'; s++)
    {
      if (((uint8_t)*s & 0xc0) != 0x80)
        {
          n++;
        }
    }

  return n;
}

/* A number: digits with at most one separator, and an exponent as a
 * result is written (E, a sign, digits)
 */

static int calc_number(FAR const char *s, FAR struct calc_tok_s *tok)
{
  FAR const char *p = s;
  bool sep = false;
  bool digits = false;

  for (; ; p++)
    {
      if (calc_digit(*p))
        {
          digits = true;
        }
      else if ((*p == ',' || *p == '.') && !sep)
        {
          sep = true;
        }
      else
        {
          break;
        }
    }

  if (!digits || *p == ',' || *p == '.')
    {
      return CALC_ESYNTAX;
    }

  if (*p == 'E' || *p == 'e')
    {
      p++;
      if (*p == '+' || *p == '-')
        {
          p++;
        }

      if (!calc_digit(*p))
        {
          return CALC_ESYNTAX;
        }

      while (calc_digit(*p))
        {
          p++;
        }
    }

  tok->kind  = TOK_NUM;
  tok->start = s;
  tok->len   = p - s;
  return CALC_OK;
}

/* The next token, from *p on */

static int calc_next(FAR const char **p, FAR struct calc_tok_s *tok)
{
  FAR const char *s = *p;
  size_t len = 1;
  int ret;

  while (*s == ' ' || *s == '\t')
    {
      s++;
    }

  memset(tok, 0, sizeof(*tok));
  switch (*s)
    {
      case '\0':
        tok->kind = TOK_END;
        len = 0;
        break;

      case '+':
        tok->kind = TOK_ADD;
        break;

      case '-':
        tok->kind = TOK_SUB;
        break;

      case '*':
        tok->kind = TOK_MUL;
        break;

      case '/':
        tok->kind = TOK_DIV;
        break;

      case '%':
        tok->kind = TOK_PCT;
        break;

      case '(':
        tok->kind = TOK_OPEN;
        break;

      case ')':
        tok->kind = TOK_CLOSE;
        break;

      case '\xc3':                /* U+00D7, U+00F7 */
        if (s[1] == '\x97' || s[1] == '\xb7')
          {
            tok->kind = s[1] == '\x97' ? TOK_MUL : TOK_DIV;
            len = 2;
            break;
          }

        return CALC_ESYNTAX;

      case '\xe2':                /* U+2212, U+2013 */
        if ((s[1] == '\x88' && s[2] == '\x92') ||
            (s[1] == '\x80' && s[2] == '\x93'))
          {
            tok->kind = TOK_SUB;
            len = 3;
            break;
          }

        return CALC_ESYNTAX;

      default:
        ret = calc_number(s, tok);
        if (ret < 0)
          {
            return ret;
          }

        len = tok->len;
        break;
    }

  *p = s + len;
  return CALC_OK;
}

/* A number's value: its text with '.' for the separator */

static int calc_value(FAR const struct calc_tok_s *tok, FAR double *v)
{
  char buf[CALC_SUM_MAX + 1];
  size_t i;

  if (tok->len >= sizeof(buf))
    {
      return CALC_ELONG;
    }

  for (i = 0; i < tok->len; i++)
    {
      buf[i] = tok->start[i] == ',' ? '.' : tok->start[i];
    }

  buf[i] = '\0';
  *v = strtod(buf, NULL);
  return calc_finite(*v) ? CALC_OK : CALC_ERANGE;
}

static int calc_push(FAR struct calc_stack_s *st, double v, bool pct)
{
  if (st->nvals >= CALC_VALUES)
    {
      return CALC_ESYNTAX;
    }

  st->vals[st->nvals] = v;
  st->pcts[st->nvals++] = pct;
  return CALC_OK;
}

static int calc_prec(uint8_t op)
{
  switch (op)
    {
      case TOK_ADD:
      case TOK_SUB:
        return 1;

      case TOK_MUL:
      case TOK_DIV:
        return 2;

      case OP_NEG:
      case OP_PLUS:
        return 3;

      default:                    /* A bracket: nothing above it */
        return 0;
    }
}

/* Apply the operator on top to the values on top */

static int calc_reduce(FAR struct calc_stack_s *st)
{
  uint8_t op = st->ops[--st->nops];
  FAR double *a;
  double big;
  double b;
  bool pct;

  if (op == OP_NEG || op == OP_PLUS)
    {
      a = &st->vals[st->nvals - 1];
      *a = op == OP_NEG ? -*a : *a;
      return CALC_OK;
    }

  b   = st->vals[--st->nvals];
  pct = st->pcts[st->nvals];
  a   = &st->vals[st->nvals - 1];

  switch (op)
    {
      case TOK_ADD:
      case TOK_SUB:
        b   = pct ? *a * b : b;
        big = calc_abs(*a) > calc_abs(b) ? calc_abs(*a) : calc_abs(b);
        *a  = calc_keep(op == TOK_ADD ? *a + b : *a - b, big);
        break;

      case TOK_MUL:
        *a *= b;
        break;

      case TOK_DIV:
        if (b == 0)
          {
            return CALC_EDIVZERO;
          }

        *a /= b;
        break;
    }

  st->pcts[st->nvals - 1] = false;
  return calc_finite(*a) ? CALC_OK : CALC_ERANGE;
}

/* Reduce while the operator on top comes before op */

static int calc_reduce_to(FAR struct calc_stack_s *st, int prec)
{
  int ret;

  while (st->nops > 0 && st->ops[st->nops - 1] != TOK_OPEN &&
         calc_prec(st->ops[st->nops - 1]) >= prec)
    {
      ret = calc_reduce(st);
      if (ret < 0)
        {
          return ret;
        }
    }

  return CALC_OK;
}

static int calc_push_op(FAR struct calc_stack_s *st, uint8_t op)
{
  if (st->nops >= CALC_OPS)
    {
      return CALC_ESYNTAX;
    }

  st->ops[st->nops++] = op;
  return CALC_OK;
}

/* A token where an operand belongs */

static int calc_operand(FAR struct calc_stack_s *st,
                        FAR const struct calc_tok_s *tok,
                        FAR bool *operand)
{
  double v;
  int ret;

  switch (tok->kind)
    {
      case TOK_NUM:
        ret = calc_value(tok, &v);
        if (ret == CALC_OK)
          {
            ret = calc_push(st, v, false);
          }

        *operand = false;
        return ret;

      case TOK_OPEN:
        return calc_push_op(st, TOK_OPEN);

      case TOK_SUB:
        return calc_push_op(st, OP_NEG);

      case TOK_ADD:
        return calc_push_op(st, OP_PLUS);

      default:
        return CALC_ESYNTAX;
    }
}

/* A token where an operator belongs */

static int calc_operator(FAR struct calc_stack_s *st,
                         FAR const struct calc_tok_s *tok,
                         FAR bool *operand)
{
  int ret;

  switch (tok->kind)
    {
      case TOK_PCT:
        st->vals[st->nvals - 1] /= 100;
        st->pcts[st->nvals - 1] = true;
        return CALC_OK;

      case TOK_ADD:
      case TOK_SUB:
      case TOK_MUL:
      case TOK_DIV:
        ret = calc_reduce_to(st, calc_prec(tok->kind));
        if (ret == CALC_OK)
          {
            ret = calc_push_op(st, tok->kind);
          }

        *operand = true;
        return ret;

      case TOK_CLOSE:
        ret = calc_reduce_to(st, 0);
        if (ret < 0)
          {
            return ret;
          }

        if (st->nops == 0)
          {
            return CALC_EBRACKET;
          }

        st->nops--;               /* Its ( */
        st->pcts[st->nvals - 1] = false;
        return CALC_OK;

      default:
        return CALC_ESYNTAX;
    }
}

/* A sum from p on, onto the stack as it stands: an operand next, or an
 * operator after the one there
 */

static int calc_run(FAR struct calc_stack_s *st, FAR const char *p,
                    bool operand, FAR double *result)
{
  struct calc_tok_s tok;
  int ret;

  for (; ; )
    {
      ret = calc_next(&p, &tok);
      if (ret < 0)
        {
          return ret;
        }

      if (tok.kind == TOK_END)
        {
          break;
        }

      ret = operand ? calc_operand(st, &tok, &operand) :
                      calc_operator(st, &tok, &operand);
      if (ret < 0)
        {
          return ret;
        }
    }

  if (operand)
    {
      return st->nvals == 0 && st->nops == 0 ? CALC_EEMPTY : CALC_ESYNTAX;
    }

  ret = calc_reduce_to(st, 0);
  if (ret < 0)
    {
      return ret;
    }

  if (st->nops > 0)
    {
      return CALC_EBRACKET;       /* A ( left open */
    }

  *result = st->vals[0];
  return CALC_OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int calc_eval(FAR const char *sum, FAR double *result)
{
  struct calc_stack_s st;

  if (calc_chars(sum) > CALC_SUM_MAX)
    {
      return CALC_ELONG;
    }

  st.nvals = 0;
  st.nops  = 0;
  return calc_run(&st, sum, true, result);
}

size_t calc_carried(FAR const char *sum, FAR const char *text)
{
  size_t len = strlen(text);
  char next;

  if (len == 0 || strncmp(sum, text, len) != 0)
    {
      return 0;
    }

  next = sum[len];
  return calc_digit(next) || next == ',' || next == '.' || next == 'E' ||
         next == 'e' ? 0 : len;
}

int calc_eval_first(FAR const char *sum, size_t len, double first,
                    FAR double *result)
{
  struct calc_stack_s st;

  if (calc_chars(sum) > CALC_SUM_MAX)
    {
      return CALC_ELONG;
    }

  if (len > strlen(sum))
    {
      return CALC_ESYNTAX;
    }

  if (!calc_finite(first))
    {
      return CALC_ERANGE;
    }

  st.nvals = 0;
  st.nops  = 0;
  calc_push(&st, first, false);
  return calc_run(&st, sum + len, false, result);
}

int calc_format(double value, char sep, FAR char *buf, size_t size)
{
  char tmp[32];
  char digits[CALC_DIGITS];
  FAR const char *p;
  FAR char *out = buf;
  int ndigits = 0;
  int exp;
  int i;

  if (!calc_finite(value))
    {
      return CALC_ERANGE;
    }

  if (size < CALC_TEXT_MAX)
    {
      return CALC_ELONG;
    }

  if (value == 0)
    {
      strcpy(buf, "0");
      return 1;
    }

  /* d.ddddddddddde+X: the digits, rounded, and the exponent */

  snprintf(tmp, sizeof(tmp), "%.*e", CALC_DIGITS - 1, value);
  p = tmp;
  if (*p == '-')
    {
      *out++ = '-';
      p++;
    }

  for (; *p != 'e' && *p != '\0'; p++)
    {
      if (calc_digit(*p) && ndigits < CALC_DIGITS)
        {
          digits[ndigits++] = *p;
        }
    }

  exp = *p == 'e' ? atoi(p + 1) : 0;
  while (ndigits > 1 && digits[ndigits - 1] == '0')
    {
      ndigits--;
    }

  if (exp >= CALC_DIGITS || exp < -4)
    {
      /* 1,23E+15 */

      *out++ = digits[0];
      if (ndigits > 1)
        {
          *out++ = sep;
          memcpy(out, digits + 1, ndigits - 1);
          out += ndigits - 1;
        }

      out += sprintf(out, "E%c%d", exp < 0 ? '-' : '+',
                     exp < 0 ? -exp : exp);
    }
  else if (exp >= 0)
    {
      /* 120000, 15,9333333333 */

      for (i = 0; i <= exp; i++)
        {
          *out++ = i < ndigits ? digits[i] : '0';
        }

      if (ndigits > exp + 1)
        {
          *out++ = sep;
          memcpy(out, digits + exp + 1, ndigits - exp - 1);
          out += ndigits - exp - 1;
        }
    }
  else
    {
      /* 0,000123 */

      *out++ = '0';
      *out++ = sep;
      for (i = exp + 1; i < 0; i++)
        {
          *out++ = '0';
        }

      memcpy(out, digits, ndigits);
      out += ndigits;
    }

  *out = '\0';
  return out - buf;
}

int calc_tidy(FAR const char *sum, char sep, FAR char *buf, size_t size)
{
  struct calc_tok_s tok;
  FAR const char *p = sum;
  FAR const char *text;
  bool operand = true;
  size_t len = 0;
  size_t n;
  size_t i;
  int ret;

  if (calc_chars(sum) > CALC_SUM_MAX)
    {
      return CALC_ELONG;
    }

  for (; ; )
    {
      ret = calc_next(&p, &tok);
      if (ret < 0)
        {
          return ret;
        }

      if (tok.kind == TOK_END)
        {
          break;
        }

      /* What the token is written as: a sign before an operand, an
       * operator after one
       */

      text = NULL;
      switch (tok.kind)
        {
          case TOK_NUM:
            operand = false;
            break;

          case TOK_ADD:
            text = operand ? "+" : " + ";
            operand = true;
            break;

          case TOK_SUB:
            text = operand ? "-" : " - ";
            operand = true;
            break;

          case TOK_MUL:
            text = " \xc3\x97 ";
            operand = true;
            break;

          case TOK_DIV:
            text = " \xc3\xb7 ";
            operand = true;
            break;

          case TOK_PCT:
            text = "%";
            break;

          case TOK_OPEN:
            text = "(";
            operand = true;
            break;

          case TOK_CLOSE:
            text = ")";
            operand = false;
            break;
        }

      n = text != NULL ? strlen(text) : tok.len;
      if (len + n >= size)
        {
          return CALC_ELONG;
        }

      if (text != NULL)
        {
          memcpy(buf + len, text, n);
        }
      else
        {
          for (i = 0; i < n; i++)
            {
              buf[len + i] = tok.start[i] == ',' || tok.start[i] == '.' ?
                             sep : tok.start[i];
            }
        }

      len += n;
    }

  if (len == 0)
    {
      return CALC_EEMPTY;
    }

  buf[len] = '\0';
  return len;
}

char calc_separator(FAR const char *language)
{
  /* The languages that write 1,5 (CLDR's decimal sign) */

  static const char commas[][3] =
  {
    "be", "bg", "cs", "da", "de", "el", "es", "et", "fi", "fr", "hr",
    "hu", "id", "it", "lt", "lv", "nb", "nl", "nn", "no", "pl", "pt",
    "ro", "ru", "sk", "sl", "sq", "sr", "sv", "tr", "uk", "vi",
  };

  size_t i;

  if (language == NULL || language[0] == '\0' || language[1] == '\0' ||
      (language[2] != '\0' && language[2] != '-' && language[2] != '_'))
    {
      return '.';
    }

  for (i = 0; i < sizeof(commas) / sizeof(commas[0]); i++)
    {
      if (language[0] == commas[i][0] && language[1] == commas[i][1])
        {
          return ',';
        }
    }

  return '.';
}
