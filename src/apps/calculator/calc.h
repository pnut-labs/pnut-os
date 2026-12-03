/****************************************************************************
 * pnut-os/src/apps/calculator/calc.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CALCULATOR_CALC_H
#define __PNUT_OS_APPS_CALCULATOR_CALC_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Calculator's evaluator (the canvas's CA1 and Tools-Spec): + - * / with
 * * and / first, brackets, and percent the shop's way.  Binary floating
 * point, shown to 12 significant digits.  Each + and - keeps 15
 * significant digits of its larger operand, which drops what binary
 * rounding leaves where a sum cancels: 19,99 - 9,99 - 10 is 0, not
 * -1,78E-15; 1E+15 + 1 - 1E+15 is 0 too.  Both separators are read (1,5
 * and 1.5); the result is written with the language's.
 *
 * A sum is UTF-8: * or U+00D7 times, / or U+00F7 divide, - or U+2212
 * (or U+2013) minus, and spaces.  Its only letter is the E of a number
 * in E notation, as calc_format() writes one (1,23E+15).  2(3), times
 * left out, is not a sum.
 */

#define CALC_SUM_MAX     64       /* A sum's characters, as typed */
#define CALC_DIGITS      12       /* Significant digits shown */
#define CALC_TEXT_MAX    24       /* A result's text, with its NUL */

/* A tidied sum's text, with its NUL: an operator grows to 4 bytes */

#define CALC_LINE_MAX    (4 * CALC_SUM_MAX + 1)

/* Why a sum gives no result: the screen's "Can't calculate" line */

#define CALC_OK          0
#define CALC_EEMPTY      (-1)     /* Nothing typed: Enter does nothing */
#define CALC_ESYNTAX     (-2)     /* Not a sum: "5 +", "* 3", "1,2,3" */
#define CALC_EBRACKET    (-3)     /* "A bracket is missing" */
#define CALC_EDIVZERO    (-4)     /* "Can't divide by 0" */
#define CALC_ERANGE      (-5)     /* "Too large" */
#define CALC_ELONG       (-6)     /* Over CALC_SUM_MAX characters, or a
                                   * buffer too small */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: calc_eval
 *
 * Description:
 *   Calculate a sum.  * and / come before + and -, left to right;
 *   brackets first.  Percent: a + b% and a - b% add or take b percent of
 *   a (200 + 10% = 220); anywhere else b% is b / 100 (200 * 10% = 20).
 *   A + or - result is rounded to 15 significant digits of its larger
 *   operand (of a, and of b percent of a).
 *
 * Input Parameters:
 *   sum    - The sum, as typed.
 *   result - Its value.
 *
 * Returned Value:
 *   CALC_OK, or a CALC_E* value.
 *
 ****************************************************************************/

int calc_eval(FAR const char *sum, FAR double *result);

/****************************************************************************
 * Name: calc_carried
 *
 * Description:
 *   Whether a sum starts with a result's text (a result carried on into
 *   the line, as calc_format() wrote it), whole: no digit, separator or E
 *   goes on from it, which would make another number.
 *
 * Returned Value:
 *   The text's length if it does; 0 if not, or for an empty text.
 *
 ****************************************************************************/

size_t calc_carried(FAR const char *sum, FAR const char *text);

/****************************************************************************
 * Name: calc_eval_first
 *
 * Description:
 *   Calculate a sum as calc_eval() does, its first len bytes a number of
 *   the value first: a result carried on, whose text is rounded to 12
 *   digits.  1 / 3 carried on as 0,333333333333, then * 3, is 1, not
 *   0,999999999999.  calc_carried() gives len.
 *
 * Returned Value:
 *   CALC_OK, or a CALC_E* value.
 *
 ****************************************************************************/

int calc_eval_first(FAR const char *sum, size_t len, double first,
                    FAR double *result);

/****************************************************************************
 * Name: calc_format
 *
 * Description:
 *   Write a result to 12 significant digits, with sep as the decimal
 *   separator and no grouping: 0,3; 15,9333333333; 999999999999.  From
 *   1E+12, and under 0,0001, in E notation: 1,23E+15, 1,5E-7.
 *
 * Returned Value:
 *   The text's length; CALC_ERANGE when value is not finite; CALC_ELONG
 *   when size is under CALC_TEXT_MAX.
 *
 ****************************************************************************/

int calc_format(double value, char sep, FAR char *buf, size_t size);

/****************************************************************************
 * Name: calc_tidy
 *
 * Description:
 *   A sum as the history shows it: U+00D7 and U+00F7 for times and
 *   divide, - for minus, a space each side of an operator between two
 *   numbers, numbers as typed but with sep: "2*14.90" gives "2 \xc3\x97
 *   14,90".  Brackets are not checked.
 *
 * Returned Value:
 *   The text's length; CALC_EEMPTY, CALC_ESYNTAX for a character that is
 *   not in a sum, or CALC_ELONG.
 *
 ****************************************************************************/

int calc_tidy(FAR const char *sum, char sep, FAR char *buf, size_t size);

/****************************************************************************
 * Name: calc_separator
 *
 * Description:
 *   The decimal separator of a language, by its tag ("pl", "en-GB"):
 *   ',' for those that write 1,5, '.' for the others and for none.
 *
 ****************************************************************************/

char calc_separator(FAR const char *language);

#endif /* __PNUT_OS_APPS_CALCULATOR_CALC_H */
