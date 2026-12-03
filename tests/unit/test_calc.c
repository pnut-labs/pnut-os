/****************************************************************************
 * pnut-os/tests/unit/test_calc.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calculator's evaluator: precedence, brackets, percent the shop's way,
 * both separators, the errors the screen names; results to 12
 * significant digits with the language's separator; sums tidied for the
 * history; a result carried on into the next sum by its value, not its
 * rounded text.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include "calc.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TIMES   "\xc3\x97"        /* U+00D7 */
#define DIVIDE  "\xc3\xb7"        /* U+00F7 */
#define MINUS   "\xe2\x88\x92"    /* U+2212 */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A sum's result, as the screen would show it in Polish */

static FAR const char *sum(FAR const char *text)
{
  static char buf[CALC_TEXT_MAX];
  double value;
  int ret;

  ret = calc_eval(text, &value);
  if (ret != CALC_OK)
    {
      snprintf(buf, sizeof(buf), "error %d", ret);
      return buf;
    }

  ret = calc_format(value, ',', buf, sizeof(buf));
  assert_true(ret > 0);
  assert_int_equal(ret, strlen(buf));
  return buf;
}

static FAR const char *fmt(double value, char sep)
{
  static char buf[CALC_TEXT_MAX];

  assert_true(calc_format(value, sep, buf, sizeof(buf)) > 0);
  return buf;
}

static void test_calc_precedence(void **state)
{
  assert_string_equal(sum("1+2"), "3");
  assert_string_equal(sum("2 + 3 * 4"), "14");
  assert_string_equal(sum("2 " TIMES " 3 + 4"), "10");
  assert_string_equal(sum("(2 + 3) " TIMES " 4"), "20");
  assert_string_equal(sum("10 " DIVIDE " 4"), "2,5");
  assert_string_equal(sum("10/4"), "2,5");
  assert_string_equal(sum("8 - 2 - 1"), "5");
  assert_string_equal(sum("8 " MINUS " 2 " MINUS " 1"), "5");
  assert_string_equal(sum("8 \xe2\x80\x93 2"), "6");
  assert_string_equal(sum("16 / 4 / 2"), "2");
  assert_string_equal(sum("2 * (3 + (4 - 1)) / 3"), "4");
  assert_string_equal(sum("((7))"), "7");
  assert_string_equal(sum("  42  "), "42");
}

static void test_calc_separators(void **state)
{
  assert_string_equal(sum("1,5 + 1.5"), "3");
  assert_string_equal(sum("(12,50 + 4) " TIMES " 3"), "49,5");
  assert_string_equal(sum(",5 + 5,"), "5,5");
  assert_string_equal(sum("0,1 + 0,2"), "0,3");

  /* A result read back, as the screen gives it */

  assert_string_equal(sum("1,23E+15 * 2"), "2,46E+15");
  assert_string_equal(sum("1,5E-7 * 2"), "3E-7");
  assert_string_equal(sum("1e3"), "1000");
  assert_string_equal(sum("2E-3"), "0,002");
}

static void test_calc_signs(void **state)
{
  assert_string_equal(sum("-5 + 2"), "-3");
  assert_string_equal(sum("2 * -3"), "-6");
  assert_string_equal(sum(MINUS "(2 + 3)"), "-5");
  assert_string_equal(sum("+5"), "5");
  assert_string_equal(sum("--5"), "5");
  assert_string_equal(sum("-2 * 3"), "-6");
  assert_string_equal(sum("0 * -1"), "0");
  assert_string_equal(sum("1 - 1"), "0");
}

static void test_calc_percent(void **state)
{
  /* The shop's way (the owner's choice A) */

  assert_string_equal(sum("200 + 10%"), "220");
  assert_string_equal(sum("200 - 10%"), "180");
  assert_string_equal(sum("200 * 10%"), "20");
  assert_string_equal(sum("200 / 10%"), "2000");

  /* Alone, and of a running total */

  assert_string_equal(sum("10%"), "0,1");
  assert_string_equal(sum("100 + 50 + 10%"), "165");
  assert_string_equal(sum("200 + (5 + 5)%"), "220");
  assert_string_equal(sum("-10%"), "-0,1");
  assert_string_equal(sum("200 + -10%"), "180");

  /* Only a whole right-hand side of + or - takes a's percent */

  assert_string_equal(sum("200 + 10% * 2"), "200,2");
  assert_string_equal(sum("200 + 2 * 10%"), "200,2");
  assert_string_equal(sum("200 + (10%)"), "200,1");
  assert_string_equal(sum("10% + 200"), "200,1");
  assert_string_equal(sum("50%%"), "0,005");
}

/* Binary floating point's leftovers, where a sum cancels: each + and -
 * keeps 15 significant digits of its larger operand, so these give 0
 * (they gave -1,7763568394E-15 and the like), and small results that are
 * not leftovers stay
 */

static void test_calc_leftovers(void **state)
{
  double value;

  assert_string_equal(sum("19,99 - 9,99 - 10"), "0");
  assert_string_equal(sum("1,10 + 2,20 - 3,30"), "0");
  assert_string_equal(sum("0,1 " TIMES " 3 - 0,3"), "0");
  assert_string_equal(sum("10000 - 9999,99 - 0,01"), "0");
  assert_string_equal(sum("123456,78 - 123456 - 0,78"), "0");
  assert_string_equal(sum("0,7 " DIVIDE " 0,1 - 7"), "0");
  assert_string_equal(sum("1,1 + 10% - 1,21"), "0");
  assert_string_equal(sum("(19,99 - 9,99 - 10) " TIMES " 1000"), "0");

  /* A 0 that is a plain one, not -0 */

  assert_int_equal(calc_eval("-19,99 + 9,99 + 10", &value), CALC_OK);
  assert_true(value == 0 && 1 / value > 0);

  /* Small, and kept: tidier than before */

  assert_string_equal(sum("1 - 0,999999999"), "1E-9");
  assert_string_equal(sum("5E-20 - 4E-20"), "1E-20");
  assert_string_equal(sum("0,3 - 0,1"), "0,2");
  assert_string_equal(sum("1E+12 + 0,5 - 1E+12"), "0,5");
  assert_string_equal(sum("1E+14 + 1 - 1E+14"), "1");

  /* Past 15 digits of the larger operand: gone, as 0,5 past 1E+15 */

  assert_string_equal(sum("1E+15 + 1 - 1E+15"), "0");

  /* Too large, before the cut and after it */

  assert_int_equal(calc_eval("1E+308 + 1E+308", &value), CALC_ERANGE);
  assert_int_equal(calc_eval("1E+300 + 1E+300%", &value), CALC_ERANGE);
  assert_int_equal(calc_eval("1,7976931348623157E+308 + 0", &value),
                   CALC_ERANGE);
}

static void test_calc_errors(void **state)
{
  double value;
  char text[CALC_SUM_MAX + 2];

  assert_int_equal(calc_eval("", &value), CALC_EEMPTY);
  assert_int_equal(calc_eval("   ", &value), CALC_EEMPTY);

  assert_int_equal(calc_eval("5 +", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval(TIMES " 3", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("1,2,3", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("1.2.3", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("2(3)", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("(2)3", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("1 2", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("()", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("abc", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("2E", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval(",", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("%", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("5 * * 2", &value), CALC_ESYNTAX);
  assert_int_equal(calc_eval("\xc3", &value), CALC_ESYNTAX);

  assert_int_equal(calc_eval("(2 + 3", &value), CALC_EBRACKET);
  assert_int_equal(calc_eval("2 + 3)", &value), CALC_EBRACKET);
  assert_int_equal(calc_eval("((2)", &value), CALC_EBRACKET);
  assert_int_equal(calc_eval(")(", &value), CALC_ESYNTAX);

  assert_int_equal(calc_eval("5 " DIVIDE " 0", &value), CALC_EDIVZERO);
  assert_int_equal(calc_eval("5 / (2 - 2)", &value), CALC_EDIVZERO);
  assert_int_equal(calc_eval("5 / 0%", &value), CALC_EDIVZERO);

  assert_int_equal(calc_eval("1E308 * 10", &value), CALC_ERANGE);
  assert_int_equal(calc_eval("1E999", &value), CALC_ERANGE);
  assert_int_equal(calc_eval("-1E308 * 10", &value), CALC_ERANGE);

  /* 64 characters (one of them two bytes) are a sum; 65 are not */

  memset(text, '1', CALC_SUM_MAX);
  text[CALC_SUM_MAX] = '\0';
  assert_int_equal(calc_eval(text, &value), CALC_OK);
  text[0] = '1';
  memcpy(text + 1, TIMES, 2);
  memset(text + 3, '1', CALC_SUM_MAX - 2);
  text[CALC_SUM_MAX + 1] = '\0';
  assert_int_equal(calc_eval(text, &value), CALC_OK);
  memset(text, '1', CALC_SUM_MAX + 1);
  text[CALC_SUM_MAX + 1] = '\0';
  assert_int_equal(calc_eval(text, &value), CALC_ELONG);

  /* As deep as 64 characters go */

  memset(text, '(', 31);
  text[31] = '1';
  memset(text + 32, ')', 31);
  text[63] = '\0';
  assert_int_equal(calc_eval(text, &value), CALC_OK);
  assert_true(value == 1.0);
}

static void test_calc_format(void **state)
{
  char buf[CALC_TEXT_MAX];

  assert_string_equal(fmt(3, ','), "3");
  assert_string_equal(fmt(0.1 + 0.2, ','), "0,3");
  assert_string_equal(fmt(0.1 + 0.2, '.'), "0.3");
  assert_string_equal(fmt(1.0 / 3, ','), "0,333333333333");
  assert_string_equal(fmt(2.0 / 3, ','), "0,666666666667");
  assert_string_equal(fmt(47.8 / 3, ','), "15,9333333333");
  assert_string_equal(fmt(2 * 14.9, ','), "29,8");
  assert_string_equal(fmt(-2.5, '.'), "-2.5");
  assert_string_equal(fmt(-0.0, ','), "0");
  assert_string_equal(fmt(0, ','), "0");
  assert_string_equal(fmt(100, ','), "100");
  assert_string_equal(fmt(120000, ','), "120000");

  /* Large: 12 digits whole, then E notation */

  assert_string_equal(fmt(999999999999.0, ','), "999999999999");
  assert_string_equal(fmt(999999999999.5, ','), "1E+12");
  assert_string_equal(fmt(1e12, ','), "1E+12");
  assert_string_equal(fmt(1.23e15, ','), "1,23E+15");
  assert_string_equal(fmt(-1.23456789012345e300, ','),
                      "-1,23456789012E+300");

  /* Small */

  assert_string_equal(fmt(0.0001, ','), "0,0001");
  assert_string_equal(fmt(0.000123456789012345, ','), "0,000123456789012");
  assert_string_equal(fmt(0.00001, ','), "1E-5");
  assert_string_equal(fmt(1.5e-7, ','), "1,5E-7");
  assert_string_equal(fmt(-4.9e-324, ','), "-4,94065645841E-324");

  /* Not a number; no room */

  assert_int_equal(calc_format(1e308 * 10, ',', buf, sizeof(buf)),
                   CALC_ERANGE);
  assert_int_equal(calc_format(1, ',', buf, CALC_TEXT_MAX - 1), CALC_ELONG);
}

static void test_calc_tidy(void **state)
{
  char buf[CALC_LINE_MAX];

  assert_int_equal(calc_tidy("2*14.90", ',', buf, sizeof(buf)),
                   strlen("2 " TIMES " 14,90"));
  assert_string_equal(buf, "2 " TIMES " 14,90");

  calc_tidy("(12.5+4)/3", ',', buf, sizeof(buf));
  assert_string_equal(buf, "(12,5 + 4) " DIVIDE " 3");

  calc_tidy("-5+" MINUS "3", '.', buf, sizeof(buf));
  assert_string_equal(buf, "-5 + -3");

  calc_tidy("  200 +10 % ", ',', buf, sizeof(buf));
  assert_string_equal(buf, "200 + 10%");

  calc_tidy("1,23E+15" TIMES "2", '.', buf, sizeof(buf));
  assert_string_equal(buf, "1.23E+15 " TIMES " 2");

  calc_tidy("-(2+3)", ',', buf, sizeof(buf));
  assert_string_equal(buf, "-(2 + 3)");

  /* Not checked: brackets, nor the value */

  calc_tidy("(5/0", ',', buf, sizeof(buf));
  assert_string_equal(buf, "(5 " DIVIDE " 0");

  assert_int_equal(calc_tidy("", ',', buf, sizeof(buf)), CALC_EEMPTY);
  assert_int_equal(calc_tidy("2a", ',', buf, sizeof(buf)), CALC_ESYNTAX);
  assert_int_equal(calc_tidy("1+1", ',', buf, 5), CALC_ELONG);
}

/* A result carried on: the sum starts with its text, whole */

static void test_calc_carried(void **state)
{
  char text[80];
  double value;

  assert_int_equal(calc_carried("0,333333333333" TIMES "3",
                                "0,333333333333"), 14);
  assert_int_equal(calc_carried("0,333333333333", "0,333333333333"), 14);
  assert_int_equal(calc_carried("1,23E+15+1", "1,23E+15"), 8);
  assert_int_equal(calc_carried("-5" TIMES "3", "-5"), 2);
  assert_int_equal(calc_carried("5 + 1", "5"), 1);

  /* Another number: a digit, a separator or an E goes on from it */

  assert_int_equal(calc_carried("0,3333333333331" TIMES "3",
                                "0,333333333333"), 0);
  assert_int_equal(calc_carried("5,5+1", "5"), 0);
  assert_int_equal(calc_carried("5.5+1", "5"), 0);
  assert_int_equal(calc_carried("5E3", "5"), 0);
  assert_int_equal(calc_carried("1,23E+156", "1,23E+15"), 0);
  assert_int_equal(calc_carried("0,33" TIMES "3", "0,333333333333"), 0);
  assert_int_equal(calc_carried("12+1", ""), 0);
  assert_int_equal(calc_carried("", "5"), 0);

  /* Its value, not its text: 1 / 3 carried on, times 3, is 1 */

  assert_int_equal(calc_eval_first("0,333333333333" TIMES "3", 14,
                                   1.0 / 3, &value), CALC_OK);
  assert_true(value == 1.0);
  assert_int_equal(calc_eval("0,333333333333" TIMES "3", &value), CALC_OK);
  assert_string_equal(fmt(value, ','), "0,999999999999");
  assert_int_equal(calc_eval_first("2,22222222222" TIMES "9" DIVIDE "2",
                                   13, 20.0 / 9, &value), CALC_OK);
  assert_string_equal(fmt(value, ','), "10");
  assert_int_equal(calc_eval_first("1,23E+15+1", 8, 1234567890123456.0,
                                   &value), CALC_OK);
  assert_string_equal(fmt(value, ','), "1,23456789012E+15");
  assert_int_equal(calc_eval_first("-5" TIMES "3", 2, -5, &value),
                   CALC_OK);
  assert_true(value == -15);
  assert_int_equal(calc_eval_first("0,5", 3, 0.5, &value), CALC_OK);
  assert_true(value == 0.5);
  assert_int_equal(calc_eval_first("200+10%", 3, 200, &value), CALC_OK);
  assert_true(value == 220);
  assert_int_equal(calc_eval_first("0,5%", 3, 0.5, &value), CALC_OK);
  assert_true(value == 0.005);

  /* The rest as calc_eval() takes it */

  assert_int_equal(calc_eval_first("0,5+", 3, 0.5, &value),
                   CALC_ESYNTAX);
  assert_int_equal(calc_eval_first("0,5(2)", 3, 0.5, &value),
                   CALC_ESYNTAX);
  assert_int_equal(calc_eval_first("0,5)", 3, 0.5, &value),
                   CALC_EBRACKET);
  assert_int_equal(calc_eval_first("0,5" DIVIDE "0", 3, 0.5, &value),
                   CALC_EDIVZERO);
  memset(text, '1', sizeof(text));
  text[sizeof(text) - 1] = '\0';
  text[1] = '+';
  assert_int_equal(calc_eval_first(text, 1, 1, &value), CALC_ELONG);
}

static void test_calc_separator(void **state)
{
  assert_int_equal(calc_separator("pl"), ',');
  assert_int_equal(calc_separator("uk"), ',');
  assert_int_equal(calc_separator("fr"), ',');
  assert_int_equal(calc_separator("pl-PL"), ',');
  assert_int_equal(calc_separator("pl_PL"), ',');
  assert_int_equal(calc_separator("en"), '.');
  assert_int_equal(calc_separator("en-GB"), '.');
  assert_int_equal(calc_separator("plx"), '.');
  assert_int_equal(calc_separator(""), '.');
  assert_int_equal(calc_separator(NULL), '.');
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_calc_precedence),
    cmocka_unit_test(test_calc_separators),
    cmocka_unit_test(test_calc_signs),
    cmocka_unit_test(test_calc_percent),
    cmocka_unit_test(test_calc_leftovers),
    cmocka_unit_test(test_calc_errors),
    cmocka_unit_test(test_calc_format),
    cmocka_unit_test(test_calc_tidy),
    cmocka_unit_test(test_calc_separator),
    cmocka_unit_test(test_calc_carried),
  };

  return cmocka_run_group_tests_name("calc", tests, NULL, NULL);
}
