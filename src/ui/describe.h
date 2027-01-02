/****************************************************************************
 * pnut-os/src/ui/describe.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_DESCRIBE_H
#define __PNUT_OS_UI_DESCRIBE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>

#include "pnut/telephony.pb.h"
#include "pnut/wifi.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The header's meters' steps */

#define DESCRIBE_STEPS  5

/* A network's name as shown: 32 bytes, each perhaps \xNN */

#define DESCRIBE_NAME_MAX  (32 * 4 + 1)

/* The last time an app may give, in UTC seconds: 9999-12-31 23:59:59.
 * Past it a year has five digits, and near the ends of the 64 bits a zone's
 * offset overflows.
 */

#define DESCRIBE_TIME_MAX  253402300799LL

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Wi-Fi's one-line state: "On · Home".  The length written. */

size_t describe_wifi(FAR const pnut_wifi_info_t *w, FAR char *buf,
                     size_t size);

/* The mobile network's: "LTE · data off" */

size_t describe_cell(FAR const pnut_telephony_info_t *t, FAR char *buf,
                     size_t size);

/* Why Wi-Fi did not do what was asked, from an answer's status and
 * error code (WifiError)
 */

FAR const char *describe_wifi_failure(int status, uint32_t code);

/* The mobile network as Cellular shows it: "Plus · home network", or what
 * keeps it from one ("Searching", "SIM locked"); the signal, "3 of 4 ·
 * -71 dBm" ("—" off the network); the SIM's state, "Ready"
 */

size_t describe_operator(FAR const pnut_telephony_info_t *t, FAR char *buf,
                         size_t size);
size_t describe_signal(FAR const pnut_telephony_info_t *t, FAR char *buf,
                       size_t size);
FAR const char *describe_sim_state(FAR const pnut_telephony_info_t *t);

/* A network's strength in a word, from its dBm */

FAR const char *describe_strength(int32_t dbm);

/* The header's meters: steps of DESCRIBE_STEPS lit for Telephony's bars
 * (0 to 4) and the battery's level (percent)
 */

uint8_t describe_signal_steps(uint32_t bars);
uint8_t describe_battery_steps(uint32_t level);

/* A name as shown (a network's, a device's, an app's own): its allowed
 * characters that every font of the pack in use draws, as they are; any
 * other (not UTF-8, a control, invisible, direction-changing, another
 * script, one a font lacks, the backslash) as its bytes, \xNN each.  So
 * are the Cyrillic letters of a word that could pass for another: one
 * that also has Latin letters, or one whose Cyrillic letters are all
 * drawn as Latin letters or digits are ("HOME" in Cyrillic).  Not every
 * look-alike is caught: a Cyrillic letter only like a Latin one shows as
 * it is, as do DINish Condensed's few twins, and a few allowed
 * characters share a glyph in some fonts (U+00D5 and U+0150 in Pnut
 * Pixel)
 */

size_t describe_name(FAR const char *name, FAR char *buf, size_t size);

/* An app's text as shown (a message, a notification, a row, the app's
 * words): as a name, but with no rule for words ("USB-" before a word in
 * Cyrillic shows as it is), and four marks more, the narrow no-break
 * space, the low quotes and the minus sign
 */

size_t describe_text(FAR const char *text, FAR char *buf, size_t size);

/* A text cut to fit, before a character it would cut in two */

size_t describe_cut(FAR const char *text, FAR char *buf, size_t size);

/* Which of two names comes first in a list, below 0 for a, 0 for the same
 * name.  Capitals do not count, nor a letter's marks ("Échecs" is before
 * "Écran" and "Fichiers"), but between names otherwise the same; "æ",
 * "œ", "ĳ" and the sharp s are the two letters they stand for.  The nine
 * letters of the Polish alphabet are letters of their own, each after the
 * plain one: "Łan" after "Luty".  French has none of the nine, so one order
 * serves every language.  Other scripts come after the Latin letters, by
 * their code points.
 */

int describe_order(FAR const char *a, FAR const char *b);

/* Whether font draws the character cp: it, or a font it falls back to,
 * has its glyph
 */

bool describe_font_draws(FAR const lv_font_t *font, uint32_t cp);

/* ... and every one of a text (as describe_text() shows it) */

bool describe_text_draws(FAR const lv_font_t *font, FAR const char *text);

/* Whether a time an app gives may be written: from 0 to that last one */

bool describe_time_ok(int64_t at);

/* "Tue, 22 Sep"; "14:07" */

size_t describe_date(FAR const struct tm *tm, FAR char *buf, size_t size);
size_t describe_clock(FAR const struct tm *tm, FAR char *buf, size_t size);

/* A day of the calendar, its weekday worked out: "Fri, 25 Sep 2026" */

size_t describe_day(unsigned int year, unsigned int month, unsigned int day,
                    FAR char *buf, size_t size);

/* A month's name (0 January), short or full; a weekday's initial, 0
 * Monday to 6 Sunday; the days a month has
 */

FAR const char *describe_month_name(int mon, bool full);
FAR const char *describe_weekday_name(int wday);  /* Short, 0 Sunday */
FAR const char *describe_initial(int i);
unsigned int describe_days_in(unsigned int year, unsigned int month);

/* A day's weekday, 0 Sunday to 6 Saturday (the Gregorian calendar) */

int describe_weekday_of(unsigned int year, unsigned int month,
                        unsigned int day);

/* When something was, against now: its clock today ("13:55"), its day
 * and clock this year ("14 Nov 18:20"), its date before ("3 Mar 2025")
 */

size_t describe_stamp(FAR const struct tm *now, FAR const struct tm *at,
                      FAR char *buf, size_t size);

/* As that, for a message in a thread, by describe_when()'s rule: on one of
 * the six days before today its weekday and clock ("Mon 18:20"), then its
 * day and clock for the last twelve months ("25 Dec 18:20"), over New Year
 * too, and its date only when it is older
 */

size_t describe_stamp_week(FAR const struct tm *now,
                           FAR const struct tm *at, FAR char *buf,
                           size_t size);

/* As describe_stamp(), shorter, for a headline: its clock today, its day
 * this year ("14 Nov"), its year before
 */

size_t describe_at(FAR const struct tm *now, FAR const struct tm *at,
                   FAR char *buf, size_t size);

/* As that, for a list's column (Cat-Rows; RFC 0037, the time in a row): on
 * one of the six days before today its weekday ("Mon"), then its day for
 * the last twelve months ("25 Dec"), both over New Year too, and its year
 * only when it is older.  Each says one day: a week ago has today's
 * weekday, so it gets its date, and today's date a year ago gets its year.
 * A time to come, and one taken or read before the clock was set (before
 * 2024), is as describe_at() writes it.
 */

size_t describe_when(FAR const struct tm *now, FAR const struct tm *at,
                     FAR char *buf, size_t size);

/* The days from one time to another, for a chart: "Fri 18 – Sat 19", or
 * by their months (dates), "18 Sep – 2 Oct"; one day alone, once
 */

size_t describe_days(FAR const struct tm *from, FAR const struct tm *to,
                     bool dates, FAR char *buf, size_t size);

/* An app's number, value times 10 to the power -decimals (9 at most), with
 * the owner's decimal sign, a minus sign before it, its unit after it as
 * the app gives it: "−4,5 mm", cut after a character where buf is short.
 * A duration in seconds: "3:42", "1:02:05".
 */

size_t describe_number(int64_t value, unsigned int decimals,
                       FAR const char *unit, FAR char *buf, size_t size);
size_t describe_duration(uint32_t seconds, FAR char *buf, size_t size);

/* A Month's day focused, its heading: "Thu 24 Sep" */

size_t describe_heading(FAR const struct tm *tm, FAR char *buf,
                        size_t size);

#endif /* __PNUT_OS_UI_DESCRIBE_H */
