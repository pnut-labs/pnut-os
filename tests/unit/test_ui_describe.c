/****************************************************************************
 * pnut-os/tests/unit/test_ui_describe.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the system UI says of the device's state (describe.c): Wi-Fi's and
 * the mobile network's one-line states, a network's strength in a word,
 * the header's meters and the date; names and an app's text as shown.  When
 * a thing was, in the packs' languages too, read by a gettext of the tests'
 * own (fake_gettext.c).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <libintl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/msg.h>
#include <pnut/tz.h>

#include "describe.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The zone of the times below: summer time from the last Sunday of March
 * to the last of October
 */

#define DAYS_RULE  "CET-1CEST,M3.5.0,M10.5.0/3"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* One of describe.c's that say when a thing was */

typedef CODE size_t (*describe_t)(FAR const struct tm *now,
                                  FAR const struct tm *at, FAR char *buf,
                                  size_t size);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The slot holding the pack of lang (the top-level Makefile's `make
 * packs`), LANG set to it; English, LANG unset, for NULL
 */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  snprintf(path, sizeof(path), "rm -rf %s/pl %s/fr",
           CONFIG_LIBC_LOCALE_PATH, CONFIG_LIBC_LOCALE_PATH);
  assert_int_equal(system(path), 0);
  if (lang == NULL)
    {
      unsetenv("LANG");
      return;
    }

  snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
  snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
  assert_int_equal(symlink(pack, path), 0);
  setenv("LANG", lang, 1);
}

static FAR const char *wifi(pnut_wifi_info_state_t state, const char *name)
{
  static char buf[64];
  pnut_wifi_info_t w;

  memset(&w, 0, sizeof(w));
  w.state = state;
  strcpy(w.name, name);
  describe_wifi(&w, buf, sizeof(buf));
  return buf;
}

static void test_describe_wifi(void **state)
{
  assert_string_equal(wifi(PNUT_WIFI_INFO_STATE_OFF, ""), "Off");
  assert_string_equal(wifi(PNUT_WIFI_INFO_STATE_ON, ""), "On");
  assert_string_equal(wifi(PNUT_WIFI_INFO_STATE_JOINING, "Home"),
                      "Joining Home");
  assert_string_equal(wifi(PNUT_WIFI_INFO_STATE_JOINING, ""), "Joining");
  assert_string_equal(wifi(PNUT_WIFI_INFO_STATE_JOINED, "Home"),
                      "On \xc2\xb7 Home");
}

static FAR const char *cell(pnut_telephony_info_modem_t modem,
                            pnut_telephony_info_reason_t reason,
                            pnut_telephony_info_sim_t sim,
                            pnut_telephony_info_registration_t reg,
                            pnut_telephony_info_tech_t tech,
                            pnut_telephony_info_data_t data)
{
  static char buf[64];
  pnut_telephony_info_t t;

  memset(&t, 0, sizeof(t));
  t.modem        = modem;
  t.reason       = reason;
  t.sim          = sim;
  t.registration = reg;
  t.tech         = tech;
  t.data         = data;
  describe_cell(&t, buf, sizeof(buf));
  return buf;
}

#define M(x)  PNUT_TELEPHONY_INFO_MODEM_##x
#define R(x)  PNUT_TELEPHONY_INFO_REASON_##x
#define S(x)  PNUT_TELEPHONY_INFO_SIM_##x
#define G(x)  PNUT_TELEPHONY_INFO_REGISTRATION_##x
#define T(x)  PNUT_TELEPHONY_INFO_TECH_##x
#define D(x)  PNUT_TELEPHONY_INFO_DATA_##x

static void test_describe_cell(void **state)
{
  assert_string_equal(cell(M(OFF), R(DISABLED), S(SIM_UNKNOWN),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "Modem off");
  assert_string_equal(cell(M(OFF), R(NO_MODEM), S(SIM_UNKNOWN),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "No modem");
  assert_string_equal(cell(M(OFF), R(NO_SIM), S(ABSENT),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "No SIM");
  assert_string_equal(cell(M(FAILED), R(NO_ANSWER), S(SIM_UNKNOWN),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "Modem failed");
  assert_string_equal(cell(M(STARTING), R(NO_REASON), S(SIM_UNKNOWN),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "Starting");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(NEEDS_PIN),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "SIM locked");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(NEEDS_PUK),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "SIM needs its PUK");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(BLOCKED),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "SIM blocked");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(SEARCHING), T(NO_TECH), D(DATA_OFF)),
                      "Searching");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(NOT_REGISTERED), T(NO_TECH), D(DATA_OFF)),
                      "No network");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(DENIED), T(NO_TECH), D(DATA_OFF)),
                      "Network refused");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(HOME), T(LTE), D(DATA_OFF)),
                      "LTE \xc2\xb7 data off");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(ROAMING), T(GSM), D(DATA_ON)),
                      "GSM \xc2\xb7 data on");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(HOME), T(LTE), D(CONNECTING)),
                      "LTE \xc2\xb7 data connecting");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(HOME), T(LTE), D(DATA_FAILED)),
                      "LTE \xc2\xb7 data failed");
  assert_string_equal(cell(M(ON), R(NO_REASON), S(READY),
                           G(HOME), T(LTE), D(DATA_STANDBY)),
                      "LTE \xc2\xb7 data on standby");
}

static void test_describe_words(void **state)
{
  assert_string_equal(describe_strength(-50), "strong");
  assert_string_equal(describe_strength(-60), "strong");
  assert_string_equal(describe_strength(-61), "fair");
  assert_string_equal(describe_strength(-75), "fair");
  assert_string_equal(describe_strength(-76), "weak");
}

static void test_describe_meters(void **state)
{
  assert_int_equal(describe_signal_steps(0), 0);
  assert_int_equal(describe_signal_steps(1), 1);
  assert_int_equal(describe_signal_steps(2), 3);
  assert_int_equal(describe_signal_steps(3), 4);
  assert_int_equal(describe_signal_steps(4), 5);
  assert_int_equal(describe_signal_steps(9), 5);

  assert_int_equal(describe_battery_steps(0), 0);
  assert_int_equal(describe_battery_steps(1), 1);
  assert_int_equal(describe_battery_steps(20), 1);
  assert_int_equal(describe_battery_steps(21), 2);
  assert_int_equal(describe_battery_steps(100), 5);
  assert_int_equal(describe_battery_steps(150), 5);
}

static void test_describe_time(void **state)
{
  struct tm tm;
  char buf[32];

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = 2026 - 1900;
  tm.tm_mon  = 8;
  tm.tm_mday = 22;
  tm.tm_wday = 2;
  tm.tm_hour = 14;
  tm.tm_min  = 7;

  describe_date(&tm, buf, sizeof(buf));
  assert_string_equal(buf, "Tue, 22 Sep");
  describe_clock(&tm, buf, sizeof(buf));
  assert_string_equal(buf, "14:07");

  tm.tm_hour = 9;
  tm.tm_min  = 5;
  describe_clock(&tm, buf, sizeof(buf));
  assert_string_equal(buf, "09:05");
}

static void test_describe_name(void **state)
{
  char buf[DESCRIBE_NAME_MAX];

  describe_name("Kawiarnia Pod Lip\xc4\x85", buf, sizeof(buf));
  assert_string_equal(buf, "Kawiarnia Pod Lip\xc4\x85");

  /* A byte that is not UTF-8 is shown as its code; so is a control */

  describe_name("Cafe\xff\x01!", buf, sizeof(buf));
  assert_string_equal(buf, "Cafe\\xff\\x01!");

  /* What the fonts cannot draw, or would draw as nothing, is shown as its
   * bytes, so that no name looks like another: a zero-width space, a
   * right-to-left override, a no-break space, a soft hyphen, a C1
   * control, an overlong '/', a surrogate; and the backslash itself
   */

  describe_name("Home\xe2\x80\x8b", buf, sizeof(buf));
  assert_string_equal(buf, "Home\\xe2\\x80\\x8b");
  describe_name("a\xe2\x80\xae" "b", buf, sizeof(buf));
  assert_string_equal(buf, "a\\xe2\\x80\\xaeb");
  describe_name("Home\xc2\xa0", buf, sizeof(buf));
  assert_string_equal(buf, "Home\\xc2\\xa0");

  /* The fonts have the translations' marks (#88), but in a name a narrow
   * no-break space looks like a space, and the low quotes like commas;
   * the euro sign is like no other
   */

  describe_name("a\xe2\x80\xaf" "b", buf, sizeof(buf));
  assert_string_equal(buf, "a\\xe2\\x80\\xafb");
  describe_name("a\xe2\x80\x9a" "b\xe2\x80\x9e", buf, sizeof(buf));
  assert_string_equal(buf, "a\\xe2\\x80\\x9ab\\xe2\\x80\\x9e");
  describe_name("5\xe2\x82\xac", buf, sizeof(buf));
  assert_string_equal(buf, "5\xe2\x82\xac");
  describe_name("Ho\xc2\xad" "me", buf, sizeof(buf));
  assert_string_equal(buf, "Ho\\xc2\\xadme");
  describe_name("x\xc2\x85", buf, sizeof(buf));
  assert_string_equal(buf, "x\\xc2\\x85");
  describe_name("\xc0\xaf", buf, sizeof(buf));
  assert_string_equal(buf, "\\xc0\\xaf");
  describe_name("\xed\xa0\x80", buf, sizeof(buf));
  assert_string_equal(buf, "\\xed\\xa0\\x80");
  describe_name("a\\xffb", buf, sizeof(buf));
  assert_string_equal(buf, "a\\x5cxffb");

  /* Letters the font has (Polish, Cyrillic), and ones it has not (Pnut
   * Pixel's missing "œ", and "¤", allowed but in no Pnut face; Greek and
   * Kazakh's Ғ, allowed in no name)
   */

  describe_name("\xc5\x81\xc3\xb3" "d\xc5\xba", buf, sizeof(buf));
  assert_string_equal(buf, "\xc5\x81\xc3\xb3" "d\xc5\xba");
  describe_name("\xd0\x87\xd0\xb6\xd0\xb0\xd0\xba", buf, sizeof(buf));
  assert_string_equal(buf, "\xd0\x87\xd0\xb6\xd0\xb0\xd0\xba");
  describe_name("c\xc5\x93ur", buf, sizeof(buf));
  assert_string_equal(buf, "c\\xc5\\x93ur");
  describe_name("5\xc2\xa4", buf, sizeof(buf));
  assert_string_equal(buf, "5\\xc2\\xa4");
  describe_name("\xce\xb1", buf, sizeof(buf));
  assert_string_equal(buf, "\\xce\\xb1");
  describe_name("\xd2\x92", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd2\\x92");

  /* A word (all up to a space) mixing Latin and Cyrillic letters could
   * pass for another name ("lilygo" with a Cyrillic "o", "T-Mobile" with
   * a Cyrillic "T"): its Cyrillic letters are shown as bytes, look-alikes
   * or not ("USB-" before a word in Cyrillic).  Words in
   * one script each are shown as they are, side by side too.  The minus
   * sign would look like a hyphen.
   */

  describe_name("lilyg\xd0\xbe", buf, sizeof(buf));
  assert_string_equal(buf, "lilyg\\xd0\\xbe");
  describe_name("l1lyg\xd0\xbe", buf, sizeof(buf));
  assert_string_equal(buf, "l1lyg\\xd0\\xbe");
  describe_name("\xd0\xa0" "ay pal", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\xa0" "ay pal");
  describe_name("\xd0\xa2-Mobile", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\xa2-Mobile");
  describe_name("USB-\xd0\xba\xd0\xb0\xd0\xb1\xd0\xb5\xd0\xbb\xd1\x8c", buf,
                sizeof(buf));
  assert_string_equal(buf, "USB-\\xd0\\xba\\xd0\\xb0\\xd0\\xb1\\xd0\\xb5"
                      "\\xd0\\xbb\\xd1\\x8c");
  describe_name("iPhone \xd0\x87\xd0\xb6\xd0\xb0\xd0\xba-5", buf,
                sizeof(buf));
  assert_string_equal(buf, "iPhone \xd0\x87\xd0\xb6\xd0\xb0\xd0\xba-5");
  describe_name("net\xe2\x88\x92" "5", buf, sizeof(buf));
  assert_string_equal(buf, "net\\xe2\\x88\\x92" "5");

  /* So are those of a word whose Cyrillic letters are all drawn as Latin
   * letters or digits are: "HOME", "ABC-12", "3" and "O2" in Cyrillic,
   * beside a Latin word or holding a byte that is not UTF-8 too.  A word
   * with one Cyrillic letter drawn as no Latin one is shown as it is, by
   * a word all of look-alikes too; a one-letter word is a word ("u")
   */

  describe_name("\xd0\x9d\xd0\x9e\xd0\x9c\xd0\x95", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\x9d\\xd0\\x9e\\xd0\\x9c\\xd0\\x95");
  describe_name("\xd0\x90\xd0\x92\xd0\xa1-12", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\x90\\xd0\\x92\\xd0\\xa1-12");
  describe_name("\xd0\x97", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\x97");
  describe_name("Cafe \xd0\x9e" "2", buf, sizeof(buf));
  assert_string_equal(buf, "Cafe \\xd0\\x9e2");
  describe_name("\xd0\x9d\xd0\x9e\xff\xd0\x9c", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\x9d\\xd0\\x9e\\xff\\xd0\\x9c");
  describe_name("\xd0\x9a\xd0\xb0\xd1\x84\xd0\xb5", buf, sizeof(buf));
  assert_string_equal(buf, "\xd0\x9a\xd0\xb0\xd1\x84\xd0\xb5");
  describe_name("\xd0\xa2\xd0\x95\xd0\xa1\xd0\xa2 "
                "\xd0\xa1\xd0\xb5\xd1\x82\xd1\x8c", buf, sizeof(buf));
  assert_string_equal(buf, "\\xd0\\xa2\\xd0\\x95\\xd0\\xa1\\xd0\\xa2 "
                      "\xd0\xa1\xd0\xb5\xd1\x82\xd1\x8c");
  describe_name("\xd0\x9a\xd0\xb0\xd1\x84\xd0\xb5 \xd1\x83 "
                "\xd0\xbc\xd0\xbe\xd1\x80\xd1\x8f", buf, sizeof(buf));
  assert_string_equal(buf, "\xd0\x9a\xd0\xb0\xd1\x84\xd0\xb5 \\xd1\\x83 "
                      "\xd0\xbc\xd0\xbe\xd1\x80\xd1\x8f");

  /* A byte that is not UTF-8 does not end a word; a space does */

  describe_name("lily\xff\xd0\xb6", buf, sizeof(buf));
  assert_string_equal(buf, "lily\\xff\\xd0\\xb6");
  describe_name("lily \xd0\xb6", buf, sizeof(buf));
  assert_string_equal(buf, "lily \xd0\xb6");

  /* No room at all: nothing written, not even the NUL */

  buf[0] = 'x';
  assert_int_equal(describe_name("Home", buf, 0), 0);
  assert_int_equal(describe_text("Home", buf, 0), 0);
  assert_int_equal(buf[0], 'x');

  /* 32 such bytes still fit */

  describe_name("\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff"
                "\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff"
                "\xff\xff\xff\xff\xff\xff\xff\xff", buf, sizeof(buf));
  assert_int_equal(strlen(buf), 32 * 4);
}

/* A name as the font pack in use draws it: DINish Condensed draws the
 * arrows it lacks from Pnut Pixel (its fallback).  It has the "œ" Pnut
 * Pixel lacks, but a name may also be drawn in Small, which is Pnut in
 * every pack and lacks it too; the names' rules stay
 */

static void test_describe_name_font(void **state)
{
  char buf[DESCRIBE_NAME_MAX];

  theme_pack_use(1);
  describe_name("c\xc5\x93ur", buf, sizeof(buf));
  assert_string_equal(buf, "c\\xc5\\x93ur");
  describe_name("lilyg\xd0\xbe", buf, sizeof(buf));
  assert_string_equal(buf, "lilyg\\xd0\\xbe");
  describe_name("a\xe2\x86\x92" "b", buf, sizeof(buf));
  assert_string_equal(buf, "a\xe2\x86\x92" "b");
  describe_name("a\xe2\x80\xaf" "b", buf, sizeof(buf));
  assert_string_equal(buf, "a\\xe2\\x80\\xafb");
  describe_name("\xce\xb1", buf, sizeof(buf));
  assert_string_equal(buf, "\\xce\\xb1");

  theme_pack_use(0);
  describe_name("c\xc5\x93ur", buf, sizeof(buf));
  assert_string_equal(buf, "c\\xc5\\x93ur");
  describe_name("a\xe2\x86\x92" "b", buf, sizeof(buf));
  assert_string_equal(buf, "a\xe2\x86\x92" "b");
}

/* An app's text: as a name, but no word is escaped for its letters (a
 * message in Russian with a Latin word joined to a Cyrillic one, a word
 * of look-alikes), and the translations' marks show (#227): the narrow
 * no-break space, the low quotes, the minus sign.  What a name escapes
 * for any other reason, a text escapes too
 */

static void test_describe_text(void **state)
{
  char buf[DESCRIBE_NAME_MAX];

  describe_text("\xd0\x9a\xd1\x83\xd0\xbf\xd0\xb8 USB-\xd0\xba\xd0\xb0"
                "\xd0\xb1\xd0\xb5\xd0\xbb\xd1\x8c", buf, sizeof(buf));
  assert_string_equal(buf, "\xd0\x9a\xd1\x83\xd0\xbf\xd0\xb8 USB-"
                      "\xd0\xba\xd0\xb0\xd0\xb1\xd0\xb5\xd0\xbb\xd1\x8c");
  describe_text("\xd0\x9d\xd0\x9e\xd0\x9c\xd0\x95", buf, sizeof(buf));
  assert_string_equal(buf, "\xd0\x9d\xd0\x9e\xd0\x9c\xd0\x95");
  describe_text("Supprimer Ola\xe2\x80\xaf?", buf, sizeof(buf));
  assert_string_equal(buf, "Supprimer Ola\xe2\x80\xaf?");
  describe_text("\xe2\x80\x9eTak\xe2\x80\x9d, \xe2\x80\x9a" "a\xe2\x80\x99",
                buf, sizeof(buf));
  assert_string_equal(buf, "\xe2\x80\x9eTak\xe2\x80\x9d, \xe2\x80\x9a"
                      "a\xe2\x80\x99");
  describe_text("\xe2\x88\x92" "5", buf, sizeof(buf));
  assert_string_equal(buf, "\xe2\x88\x92" "5");

  describe_text("Cafe\xff\x01!", buf, sizeof(buf));
  assert_string_equal(buf, "Cafe\\xff\\x01!");
  describe_text("a\xe2\x80\xae" "b\xe2\x80\x8b", buf, sizeof(buf));
  assert_string_equal(buf, "a\\xe2\\x80\\xae" "b\\xe2\\x80\\x8b");
  describe_text("Home\xc2\xa0", buf, sizeof(buf));
  assert_string_equal(buf, "Home\\xc2\\xa0");
  describe_text("a\\xffb", buf, sizeof(buf));
  assert_string_equal(buf, "a\\x5cxffb");
  describe_text("c\xc5\x93ur \xce\xb1", buf, sizeof(buf));
  assert_string_equal(buf, "c\\xc5\\x93ur \\xce\\xb1");
}

/* A code point as UTF-8 (to U+FFFF) */

static void utf8(uint32_t cp, FAR char *buf)
{
  if (cp < 0x80)
    {
      buf[0] = (char)cp;
      buf[1] = '\0';
    }
  else if (cp < 0x800)
    {
      buf[0] = (char)(0xc0 | cp >> 6);
      buf[1] = (char)(0x80 | (cp & 0x3f));
      buf[2] = '\0';
    }
  else
    {
      buf[0] = (char)(0xe0 | cp >> 12);
      buf[1] = (char)(0x80 | (cp >> 6 & 0x3f));
      buf[2] = (char)(0x80 | (cp & 0x3f));
      buf[3] = '\0';
    }
}

/* Whether a name, or a text, of the one character cp shows it as it is */

static bool shown(uint32_t cp, bool text)
{
  char in[4];
  char out[16];

  utf8(cp, in);
  if (text)
    {
      describe_text(in, out, sizeof(out));
    }
  else
    {
      describe_name(in, out, sizeof(out));
    }

  return strcmp(in, out) == 0;
}

/* Whether font (or the font it falls back to) draws a and b alike: the
 * same advance, box and pixels (1 bpp, mkfont.py's plain bitmaps)
 */

static bool glyph_same(FAR const lv_font_t *font, uint32_t a, uint32_t b)
{
  FAR const lv_font_fmt_txt_glyph_dsc_t *ga;
  FAR const lv_font_fmt_txt_glyph_dsc_t *gb;
  FAR const lv_font_fmt_txt_dsc_t *fa;
  FAR const lv_font_fmt_txt_dsc_t *fb;
  lv_font_glyph_dsc_t da;
  lv_font_glyph_dsc_t db;

  if (!lv_font_get_glyph_dsc(font, &da, a, 0) ||
      !lv_font_get_glyph_dsc(font, &db, b, 0) ||
      da.adv_w != db.adv_w || da.box_w != db.box_w ||
      da.box_h != db.box_h || da.ofs_x != db.ofs_x ||
      da.ofs_y != db.ofs_y || da.box_w == 0 || da.box_h == 0)
    {
      return false;
    }

  fa = da.resolved_font->dsc;
  fb = db.resolved_font->dsc;
  assert_int_equal(fa->bpp, 1);
  assert_int_equal(fb->bpp, 1);
  assert_int_equal(fa->bitmap_format, LV_FONT_FMT_TXT_PLAIN);
  assert_int_equal(fb->bitmap_format, LV_FONT_FMT_TXT_PLAIN);
  ga = &fa->glyph_dsc[da.gid.index];
  gb = &fb->glyph_dsc[db.gid.index];
  return memcmp(fa->glyph_bitmap + ga->bitmap_index,
                fb->glyph_bitmap + gb->bitmap_index,
                (da.box_w * da.box_h + 7) / 8) == 0;
}

/* The twins' list (describe.c) against the fonts: in every pack, a
 * Cyrillic letter that a font a name may be drawn in draws as a Latin
 * letter or a digit, pixel for pixel, is on it (but DINish Condensed's
 * small ghe and pe, left as they are); and each on it is so drawn in
 * Pnut Pixel's pack.  A font redrawn that makes a new twin fails here.
 */

static void test_describe_twins(void **state)
{
  FAR const struct theme_pack_s *pack;
  FAR const lv_font_t *fonts[6];

  static const uint16_t more[] =
  {
    0x401, 0x404, 0x406, 0x407, 0x40e, 0x451, 0x454, 0x456, 0x457, 0x45e,
    0x490, 0x491
  };

  uint32_t cy;
  uint32_t like;
  uint32_t lat;
  size_t f;
  bool dinish;
  bool pnut;
  bool twin;
  int twins;
  int i;
  int p;

  for (p = 0; p < THEME_PACKS; p++)
    {
      theme_pack_use(p);
      pack = &g_theme_packs[p];
      fonts[0] = pack->text;
      fonts[1] = pack->text_bold;
      fonts[2] = pack->large;
      fonts[3] = pack->large_bold;
      fonts[4] = pack->small;
      fonts[5] = pack->big;
      dinish = strcmp(pack->id, "dinish") == 0;
      pnut = strcmp(pack->id, "pnutpixel") == 0;
      twins = 0;
      for (i = 0; i < 0x40 + (int)(sizeof(more) / sizeof(more[0])); i++)
        {
          cy = i < 0x40 ? 0x410 + i : more[i - 0x40];
          if (!shown(cy, true))
            {
              continue;           /* Not drawn: its bytes in any name */
            }

          twin = !shown(cy, false);
          like = 0;
          for (lat = 0x21; lat <= 0x17f && like == 0; lat++)
            {
              if (!shown(lat, false))
                {
                  continue;
                }

              for (f = 0; f < sizeof(fonts) / sizeof(fonts[0]); f++)
                {
                  if (glyph_same(fonts[f], cy, lat))
                    {
                      like = lat;
                      break;
                    }
                }
            }

          twins += like != 0;
          if (dinish && (cy == 0x433 || cy == 0x43f))
            {
              assert_true(like != 0 && !twin);
              continue;           /* Ghe and pe, as r and n: left so */
            }

          if (like != 0 && !twin)
            {
              print_message("%s: U+%04X is drawn as U+%04X, and is not "
                            "on describe.c's twins' list\n",
                            pack->id, (unsigned int)cy,
                            (unsigned int)like);
              fail();
            }

          if (pnut && twin && like == 0)
            {
              print_message("U+%04X is on describe.c's twins' list, and "
                            "Pnut Pixel draws it as no Latin letter\n",
                            (unsigned int)cy);
              fail();
            }
        }

      /* Each pack's own fonts compared, not one pack's thrice */

      assert_true(twins >= 20);
    }

  theme_pack_use(0);
}

static void test_describe_wifi_failure(void **state)
{
  assert_string_equal(describe_wifi_failure(PNUT_STATUS_INVALID,
                                            PNUT_WIFI_ERROR_CODE_REFUSED),
                      "Wrong password, or out of reach");
  assert_string_equal(describe_wifi_failure(PNUT_STATUS_UNAVAILABLE,
                                            PNUT_WIFI_ERROR_CODE_OFF),
                      "Wi-Fi is off");
  assert_string_equal(describe_wifi_failure(PNUT_STATUS_TIMEOUT, 0),
                      "Wi-Fi did not answer");
  assert_string_equal(describe_wifi_failure(PNUT_STATUS_INTERNAL, 0),
                      "Wi-Fi failed");
}

static void test_describe_sim_state(void **state)
{
  pnut_telephony_info_t t;

  memset(&t, 0, sizeof(t));
  t.modem = PNUT_TELEPHONY_INFO_MODEM_ON;
  t.sim   = PNUT_TELEPHONY_INFO_SIM_READY;
  assert_string_equal(describe_sim_state(&t), "Ready");
  t.sim = PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN;
  assert_string_equal(describe_sim_state(&t), "SIM locked");

  /* The modem off: nothing known of the SIM */

  t.modem = PNUT_TELEPHONY_INFO_MODEM_OFF;
  t.sim   = PNUT_TELEPHONY_INFO_SIM_SIM_UNKNOWN;
  assert_string_equal(describe_sim_state(&t), "\xe2\x80\x94");
}

/* When a thing was: the clock today; its day and clock this year, in a
 * headline its day alone, in a list its weekday; its date before.  A
 * headline and a header's tag go by the year, over New Year too.
 */

static void test_describe_stamp(void **state)
{
  struct tm now;
  struct tm at;
  char buf[32];

  memset(&now, 0, sizeof(now));
  now.tm_year = 126;
  now.tm_yday = 320;
  now.tm_mon  = 10;
  now.tm_mday = 17;
  now.tm_wday = 2;
  now.tm_hour = 14;
  now.tm_min  = 7;

  at = now;
  at.tm_hour = 9;
  at.tm_min  = 5;
  describe_stamp(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "09:05");
  describe_when(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "09:05");

  at.tm_yday = 319;
  at.tm_mday = 16;
  at.tm_wday = 1;
  describe_stamp(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "16 Nov 09:05");
  describe_at(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "16 Nov");           /* A headline's */
  describe_when(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "Mon");

  at.tm_year = 125;
  at.tm_mon  = 2;
  at.tm_mday = 3;
  describe_stamp(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "3 Mar 2025");
  describe_when(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "2025");

  at.tm_yday = 352;
  at.tm_mon  = 11;
  at.tm_mday = 19;
  describe_stamp(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "19 Dec 2025");
  describe_at(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "2025");
  describe_when(&now, &at, buf, sizeof(buf));
  assert_string_equal(buf, "19 Dec");
}

/* An instant, from its wall time in DAYS_RULE's zone (the first of the two
 * an autumn's night has)
 */

static time_t wall(int year, int month, int day, int hour, int minute)
{
  struct pnut_tz_s tz;
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = year - 1900;
  tm.tm_mon  = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min  = minute;
  assert_int_equal(pnut_tz_parse(DAYS_RULE, &tz), 0);
  return pnut_tz_utc(&tz, &tm);
}

/* What is said at now of a thing that was at at, by one of describe.c's */

static FAR const char *written(describe_t describe, time_t now, time_t at)
{
  static char buf[32];
  struct pnut_tz_s tz;
  struct tm n;
  struct tm a;
  size_t len;

  assert_int_equal(pnut_tz_parse(DAYS_RULE, &tz), 0);
  pnut_tz_local(&tz, now, &n, NULL);
  pnut_tz_local(&tz, at, &a, NULL);
  len = describe(&n, &a, buf, sizeof(buf));
  assert_int_equal(len, strlen(buf));
  return buf;
}

/* ... a list's row; and a message in a thread */

static FAR const char *when(time_t now, time_t at)
{
  return written(describe_when, now, at);
}

static FAR const char *said(time_t now, time_t at)
{
  return written(describe_stamp_week, now, at);
}

/* A list's days: today the clock, the six days before it their weekday,
 * then the day and the month, past twelve months the year.  Days are the
 * calendar's: one begins at midnight, whatever the hours since.
 */

static void test_describe_when_days(void **state)
{
  time_t now = wall(2026, 11, 17, 14, 7);       /* A Tuesday */

  assert_string_equal(when(now, now), "14:07");
  assert_string_equal(when(now, wall(2026, 11, 17, 0, 0)), "00:00");
  assert_string_equal(when(now, wall(2026, 11, 16, 23, 59)), "Mon");
  assert_string_equal(when(now, wall(2026, 11, 15, 12, 0)), "Sun");
  assert_string_equal(when(now, wall(2026, 11, 14, 12, 0)), "Sat");
  assert_string_equal(when(now, wall(2026, 11, 13, 12, 0)), "Fri");
  assert_string_equal(when(now, wall(2026, 11, 12, 12, 0)), "Thu");
  assert_string_equal(when(now, wall(2026, 11, 11, 0, 0)), "Wed");

  /* Seven days back its weekday would be today's */

  assert_string_equal(when(now, wall(2026, 11, 10, 23, 59)), "10 Nov");
  assert_string_equal(when(now, wall(2026, 9, 14, 12, 0)), "14 Sep");
  assert_string_equal(when(now, wall(2025, 11, 16, 12, 0)), "2025");

  /* As the day begins, and as it ends */

  now = wall(2026, 11, 17, 0, 0);
  assert_string_equal(when(now, now), "00:00");
  assert_string_equal(when(now, now - 60), "Mon");
  assert_string_equal(when(now, wall(2026, 11, 11, 0, 0)), "Wed");
  assert_string_equal(when(now, wall(2026, 11, 10, 23, 59)), "10 Nov");

  now = wall(2026, 11, 17, 23, 59);
  assert_string_equal(when(now, wall(2026, 11, 17, 0, 0)), "00:00");
  assert_string_equal(when(now, wall(2026, 11, 11, 0, 0)), "Wed");
  assert_string_equal(when(now, wall(2026, 11, 10, 23, 59)), "10 Nov");
}

/* ... over New Year, after a year of 365 days and one of 366: the weekday
 * still, six days back; and over a 29 February
 */

static void test_describe_when_years(void **state)
{
  time_t now = wall(2027, 1, 1, 0, 5);          /* A Friday */

  assert_string_equal(when(now, wall(2026, 12, 31, 23, 55)), "Thu");
  assert_string_equal(when(now, wall(2026, 12, 26, 0, 0)), "Sat");
  assert_string_equal(when(now, wall(2026, 12, 25, 23, 59)), "25 Dec");

  now = wall(2027, 1, 6, 12, 0);
  assert_string_equal(when(now, wall(2026, 12, 31, 12, 0)), "Thu");
  assert_string_equal(when(now, wall(2026, 12, 30, 12, 0)), "30 Dec");
  assert_string_equal(when(now, wall(2025, 12, 31, 12, 0)), "2025");

  now = wall(2025, 1, 2, 12, 0);                /* After 2024's 366 */
  assert_string_equal(when(now, wall(2024, 12, 27, 0, 0)), "Fri");
  assert_string_equal(when(now, wall(2024, 12, 26, 23, 59)), "26 Dec");

  now = wall(2028, 3, 3, 12, 0);
  assert_string_equal(when(now, wall(2028, 2, 29, 12, 0)), "Tue");
  assert_string_equal(when(now, wall(2028, 2, 26, 0, 0)), "Sat");
  assert_string_equal(when(now, wall(2028, 2, 25, 23, 59)), "25 Feb");
}

/* The day and the month for the last twelve months, over New Year too: as
 * with the weekday, each says one day only, so today's own date, a year
 * ago, is the year alone, whatever the hour.
 */

static void test_describe_when_months(void **state)
{
  time_t now = wall(2026, 11, 17, 14, 7);

  assert_string_equal(when(now, wall(2026, 1, 1, 0, 0)), "1 Jan");
  assert_string_equal(when(now, wall(2025, 12, 31, 23, 59)), "31 Dec");
  assert_string_equal(when(now, wall(2025, 11, 18, 0, 0)), "18 Nov");
  assert_string_equal(when(now, wall(2025, 11, 17, 23, 59)), "2025");
  assert_string_equal(when(now, wall(2025, 11, 17, 14, 7)), "2025");
  assert_string_equal(when(now, wall(2025, 11, 17, 0, 0)), "2025");
  assert_string_equal(when(now, wall(2025, 11, 16, 23, 59)), "2025");
  assert_string_equal(when(now, wall(2024, 12, 31, 12, 0)), "2024");

  /* On New Year's day, and on the day before it */

  now = wall(2027, 1, 1, 12, 0);
  assert_string_equal(when(now, wall(2026, 11, 30, 12, 0)), "30 Nov");
  assert_string_equal(when(now, wall(2026, 1, 2, 0, 0)), "2 Jan");
  assert_string_equal(when(now, wall(2026, 1, 1, 23, 59)), "2026");
  assert_string_equal(when(now, wall(2025, 12, 31, 12, 0)), "2025");

  now = wall(2026, 12, 31, 12, 0);
  assert_string_equal(when(now, wall(2026, 1, 1, 0, 0)), "1 Jan");
  assert_string_equal(when(now, wall(2025, 12, 31, 23, 59)), "2025");
}

/* ... about a 29 February: the month and the day are compared, never the
 * day of the year, one more from March on in a leap year
 */

static void test_describe_when_leap(void **state)
{
  time_t now = wall(2028, 2, 29, 12, 0);

  assert_string_equal(when(now, wall(2027, 3, 1, 0, 0)), "1 Mar");
  assert_string_equal(when(now, wall(2027, 2, 28, 23, 59)), "2027");

  now = wall(2028, 2, 28, 12, 0);
  assert_string_equal(when(now, wall(2027, 3, 1, 0, 0)), "1 Mar");
  assert_string_equal(when(now, wall(2027, 2, 28, 23, 59)), "2027");

  now = wall(2029, 2, 28, 12, 0);
  assert_string_equal(when(now, wall(2028, 3, 1, 12, 0)), "1 Mar");
  assert_string_equal(when(now, wall(2028, 2, 29, 0, 0)), "29 Feb");
  assert_string_equal(when(now, wall(2028, 2, 28, 23, 59)), "2028");

  now = wall(2029, 3, 1, 12, 0);
  assert_string_equal(when(now, wall(2028, 3, 2, 0, 0)), "2 Mar");
  assert_string_equal(when(now, wall(2028, 3, 1, 23, 59)), "2028");
  assert_string_equal(when(now, wall(2028, 2, 29, 12, 0)), "2028");

  now = wall(2028, 3, 1, 12, 0);
  assert_string_equal(when(now, wall(2027, 3, 2, 0, 0)), "2 Mar");
  assert_string_equal(when(now, wall(2027, 3, 1, 23, 59)), "2027");
}

/* ... over a change of the clocks: a day of 23 hours and one of 25 are a
 * day each.  Six days back may be under 144 hours ago, or over 168.
 */

static void test_describe_when_clocks(void **state)
{
  time_t now = wall(2027, 3, 29, 0, 10);        /* After the 23 hours */

  assert_true(now - wall(2027, 3, 22, 23, 59) < 6 * 86400);
  assert_string_equal(when(now, wall(2027, 3, 28, 23, 50)), "Sun");
  assert_string_equal(when(now, wall(2027, 3, 28, 0, 0)), "Sun");
  assert_string_equal(when(now, wall(2027, 3, 23, 0, 0)), "Tue");
  assert_string_equal(when(now, wall(2027, 3, 22, 23, 59)), "22 Mar");

  now = wall(2026, 10, 26, 23, 50);             /* After the 25 */
  assert_true(now - wall(2026, 10, 20, 0, 0) > 7 * 86400);
  assert_string_equal(when(now, wall(2026, 10, 25, 2, 30)), "Sun");
  assert_string_equal(when(now, wall(2026, 10, 25, 2, 30) + 3600), "Sun");
  assert_string_equal(when(now, wall(2026, 10, 20, 0, 0)), "Tue");
  assert_string_equal(when(now, wall(2026, 10, 19, 23, 59)), "19 Oct");
}

/* Nothing that would mislead: a time to come (the clock was wrong then, or
 * is now) reads as its date, in another year its year, and so does one
 * taken before the clock was set, or read while it is not
 */

static void test_describe_when_misled(void **state)
{
  time_t now = wall(2026, 11, 17, 14, 7);

  assert_string_equal(when(now, wall(2026, 11, 17, 23, 0)), "23:00");
  assert_string_equal(when(now, wall(2026, 11, 18, 0, 0)), "18 Nov");
  assert_string_equal(when(now, wall(2026, 11, 23, 12, 0)), "23 Nov");
  assert_string_equal(when(now, wall(2027, 1, 1, 12, 0)), "2027");
  assert_string_equal(when(wall(2026, 12, 31, 12, 0),
                           wall(2027, 1, 1, 12, 0)), "2027");
  assert_string_equal(when(wall(2026, 1, 2, 12, 0),
                           wall(2027, 12, 31, 12, 0)), "2027");

  /* From 1970 on, or from the year a board starts with */

  assert_string_equal(when(now, 3600), "1970");
  assert_string_equal(when(3 * 86400, now), "2026");
  assert_string_equal(when(3 * 86400, 86400), "2 Jan");
  assert_string_equal(when(368 * 86400, 360 * 86400), "1970");
  assert_string_equal(when(wall(2011, 1, 4, 12, 0),
                           wall(2011, 1, 2, 12, 0)), "2 Jan");
  assert_string_equal(when(wall(2012, 1, 20, 12, 0),
                           wall(2011, 12, 31, 12, 0)), "2011");
  assert_string_equal(when(wall(2024, 1, 2, 12, 0),
                           wall(2023, 12, 31, 12, 0)), "2023");
  assert_string_equal(when(wall(2024, 1, 20, 12, 0),
                           wall(2023, 12, 1, 12, 0)), "2023");
  assert_string_equal(when(wall(2025, 1, 20, 12, 0),
                           wall(2024, 12, 1, 12, 0)), "1 Dec");
}

/* A message in a thread: its clock on any day of the last twelve months,
 * after the weekday on the six days before today, after the day and the
 * month before them; older its whole date
 */

static void test_describe_stamp_week(void **state)
{
  time_t now = wall(2026, 11, 17, 14, 7);

  assert_string_equal(said(now, wall(2026, 11, 17, 0, 0)), "00:00");
  assert_string_equal(said(now, wall(2026, 11, 16, 23, 59)), "Mon 23:59");
  assert_string_equal(said(now, wall(2026, 11, 11, 0, 0)), "Wed 00:00");
  assert_string_equal(said(now, wall(2026, 11, 10, 23, 59)),
                      "10 Nov 23:59");
  assert_string_equal(said(now, wall(2026, 11, 18, 9, 5)), "18 Nov 09:05");
  assert_string_equal(said(now, wall(2025, 11, 18, 0, 0)),
                      "18 Nov 00:00");
  assert_string_equal(said(now, wall(2025, 11, 17, 23, 59)),
                      "17 Nov 2025");
  assert_string_equal(said(now, wall(2025, 9, 14, 9, 5)), "14 Sep 2025");
  assert_string_equal(said(now, wall(2027, 1, 1, 9, 5)), "1 Jan 2027");
  assert_string_equal(said(3 * 86400, 86400), "2 Jan 01:00");

  now = wall(2027, 1, 1, 0, 5);
  assert_string_equal(said(now, wall(2026, 12, 31, 23, 55)), "Thu 23:55");
  assert_string_equal(said(now, wall(2026, 12, 25, 23, 59)),
                      "25 Dec 23:59");
  assert_string_equal(said(now, wall(2026, 1, 1, 23, 59)), "1 Jan 2026");
}

/* ... in Polish and in French, the library's short names */

static void test_describe_when_languages(void **state)
{
  time_t now = wall(2026, 11, 17, 14, 7);

  slot("pl");
  assert_string_equal(when(now, wall(2026, 11, 17, 9, 5)), "09:05");
  assert_string_equal(when(now, wall(2026, 11, 16, 9, 5)), "pon.");
  assert_string_equal(when(now, wall(2026, 11, 15, 9, 5)), "niedz.");
  assert_string_equal(when(now, wall(2026, 11, 11, 9, 5)),
                      "\xc5\x9br.");
  assert_string_equal(when(now, wall(2026, 11, 10, 9, 5)), "10 lis");
  assert_string_equal(when(wall(2027, 1, 1, 12, 0),
                           wall(2026, 12, 31, 9, 5)), "czw.");
  assert_string_equal(said(now, wall(2026, 11, 16, 9, 5)), "pon. 09:05");
  assert_string_equal(said(now, wall(2026, 11, 10, 9, 5)), "10 lis 09:05");
  assert_string_equal(when(now, wall(2025, 12, 25, 9, 5)), "25 gru");
  assert_string_equal(said(now, wall(2025, 12, 25, 9, 5)), "25 gru 09:05");
  assert_string_equal(when(now, wall(2025, 11, 17, 9, 5)), "2025");
  assert_string_equal(said(now, wall(2025, 11, 17, 9, 5)), "17 lis 2025");

  slot("fr");
  assert_string_equal(when(now, wall(2026, 11, 17, 9, 5)), "09:05");
  assert_string_equal(when(now, wall(2026, 11, 16, 9, 5)), "lun.");
  assert_string_equal(when(now, wall(2026, 11, 15, 9, 5)), "dim.");
  assert_string_equal(when(now, wall(2026, 11, 11, 9, 5)), "mer.");
  assert_string_equal(when(now, wall(2026, 11, 10, 9, 5)), "10 nov.");
  assert_string_equal(when(wall(2027, 1, 1, 12, 0),
                           wall(2026, 12, 31, 9, 5)), "jeu.");
  assert_string_equal(said(now, wall(2026, 11, 16, 9, 5)), "lun. 09:05");
  assert_string_equal(said(now, wall(2026, 11, 10, 9, 5)),
                      "10 nov. 09:05");
  assert_string_equal(when(now, wall(2025, 12, 25, 9, 5)),
                      "25 d\xc3\xa9" "c.");
  assert_string_equal(said(now, wall(2025, 12, 25, 9, 5)),
                      "25 d\xc3\xa9" "c. 09:05");
  assert_string_equal(when(now, wall(2025, 11, 17, 9, 5)), "2025");
  assert_string_equal(said(now, wall(2025, 11, 17, 9, 5)),
                      "17 nov. 2025");
}

/* English again, whether the test passed or not */

static int english(void **state)
{
  slot(NULL);
  return 0;
}

/* An app's numbers: the decimals it gives, kept; a minus sign, on a value
 * under 1 too; its unit as given; the largest there is.  A duration: its
 * hours only when it has any.
 */

static void test_describe_number(void **state)
{
  char buf[48];

  describe_number(0, 0, "", buf, sizeof(buf));
  assert_string_equal(buf, "0");
  describe_number(45, 1, " mm", buf, sizeof(buf));
  assert_string_equal(buf, "4.5 mm");
  describe_number(40, 1, " mm", buf, sizeof(buf));
  assert_string_equal(buf, "4.0 mm");
  describe_number(-5, 2, "\xc2\xb0", buf, sizeof(buf));
  assert_string_equal(buf, "\xe2\x88\x92" "0.05\xc2\xb0");
  describe_number(INT64_MIN, 4, "", buf, sizeof(buf));
  assert_string_equal(buf, "\xe2\x88\x92" "922337203685477.5808");
  assert_int_equal(describe_number(123456, 0, "", buf, 4), 3);
  assert_string_equal(buf, "123");

  /* Never cut inside a character: a unit of 2 bytes, the minus of 3 */

  assert_int_equal(describe_number(4, 0, "\xc2\xb0" "C", buf, 4), 3);
  assert_string_equal(buf, "4\xc2\xb0");
  assert_int_equal(describe_number(4, 0, "\xc2\xb0" "C", buf, 3), 1);
  assert_string_equal(buf, "4");
  assert_int_equal(describe_number(-4, 0, "", buf, 3), 0);
  assert_string_equal(buf, "");

  describe_duration(0, buf, sizeof(buf));
  assert_string_equal(buf, "0:00");
  describe_duration(3599, buf, sizeof(buf));
  assert_string_equal(buf, "59:59");
  describe_duration(3725, buf, sizeof(buf));
  assert_string_equal(buf, "1:02:05");
}

/* The days a chart spans: by their weekdays, or by their months; one alone
 * once, but not the same day a year later
 */

static void test_describe_days(void **state)
{
  struct tm from;
  struct tm to;
  char buf[48];

  memset(&from, 0, sizeof(from));
  from.tm_year = 126;
  from.tm_yday = 264;
  from.tm_mon  = 8;
  from.tm_mday = 22;
  from.tm_wday = 2;
  to = from;
  describe_days(&from, &to, false, buf, sizeof(buf));
  assert_string_equal(buf, "Tue 22");

  to.tm_yday = 265;
  to.tm_mday = 23;
  to.tm_wday = 3;
  describe_days(&from, &to, false, buf, sizeof(buf));
  assert_string_equal(buf, "Tue 22 \xe2\x80\x93 Wed 23");
  describe_days(&from, &to, true, buf, sizeof(buf));
  assert_string_equal(buf, "22 Sep \xe2\x80\x93 23 Sep");
  assert_int_equal(describe_days(&from, &to, true, buf, 10), 7);
  assert_string_equal(buf, "22 Sep ");    /* Not half the dash */

  to = from;
  to.tm_year = 127;
  to.tm_wday = 3;
  describe_days(&from, &to, false, buf, sizeof(buf));
  assert_string_equal(buf, "Tue 22 \xe2\x80\x93 Wed 22");
}

/* The times an app may give: from 0 to the year 9999's last second */

static void test_describe_time_ok(void **state)
{
  assert_true(describe_time_ok(0));
  assert_true(describe_time_ok(253402300799LL));
  assert_false(describe_time_ok(-1));
  assert_false(describe_time_ok(253402300800LL));
  assert_false(describe_time_ok(INT64_MIN));
  assert_false(describe_time_ok(INT64_MAX));
}

/* Whether a font draws a text whole: the Numerals a temperature, not a
 * percent sign nor a letter; the text all of it, not what is not UTF-8
 */

static void test_describe_text_draws(void **state)
{
  assert_true(describe_text_draws(&g_ui_num_m,
                                  "\xe2\x88\x92" "4.5\xc2\xb0"));
  assert_false(describe_text_draws(&g_ui_num_m, "72 %"));
  assert_false(describe_text_draws(&g_ui_num_m, "4\xc2\xb0" "C"));
  assert_true(describe_text_draws(&g_ui_text, "72 % \xc4\x85"));
  assert_false(describe_text_draws(&g_ui_text, "\xc4"));
  assert_true(describe_text_draws(&g_ui_num_m, ""));
}

/* The order of names in a list: each before all that follow it, either way
 * asked, and as itself
 */

static void in_order(FAR const char * const *names, int n)
{
  int i;
  int j;

  for (i = 0; i < n; i++)
    {
      assert_int_equal(describe_order(names[i], names[i]), 0);
      for (j = i + 1; j < n; j++)
        {
          if (describe_order(names[i], names[j]) >= 0 ||
              describe_order(names[j], names[i]) <= 0)
            {
              fail_msg("%s is not before %s", names[i], names[j]);
            }
        }
    }
}

#define IN_ORDER(names)  in_order(names, sizeof(names) / sizeof(names[0]))

static void test_describe_order(void **state)
{
  /* The Polish alphabet: its nine letters each after the plain one, in
   * capitals and small, at a word's start and inside
   */

  static FAR const char * const polish[] =
  {
    "Azyl", "Ąka", "Bak", "bąk", "Bez", "Cztery", "Ćma", "Dom", "Ezop",
    "Ęsy", "Film", "Las", "Lód", "Luty", "Łan", "łąka", "Łzy", "Mapa",
    "Nuty", "Ńka", "Ozon", "Ósemka", "Pliki", "Szachy", "Ścieżki", "Tor",
    "Zegar", "Zwoje", "Źródła", "Żaby"
  };

  /* French: a letter with a mark as the plain one, a ligature as its two;
   * the marks count only between names otherwise the same
   */

  static FAR const char * const french[] =
  {
    "Âge d’or", "Agenda", "Ça va", "Calculatrice", "Calendrier",
    "Cote", "Coté", "Côte", "Côté", "Échecs", "Écran", "Editeur",
    "Été", "Évier", "Fichiers", "Messages", "Météo", "Minuteur",
    "Noël", "Note", "Œuvre", "Où", "Ouvert"
  };

  /* Digits before letters, a name before a longer one; a capital does not
   * count but between names otherwise the same
   */

  static FAR const char * const plain[] =
  {
    "", "2048", "Radio", "radio", "Radio 2", "Radiology", "rADIUS",
    "Zebra"
  };

  /* The Dutch ligature, its two letters too */

  static FAR const char * const dutch[] =
  {
    "Iglo", "Ĳs", "Ijzer", "Jas"
  };

  IN_ORDER(polish);
  IN_ORDER(french);
  IN_ORDER(dutch);
  IN_ORDER(plain);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_describe_wifi),
    cmocka_unit_test(test_describe_cell),
    cmocka_unit_test(test_describe_words),
    cmocka_unit_test(test_describe_meters),
    cmocka_unit_test(test_describe_time),
    cmocka_unit_test(test_describe_name),
    cmocka_unit_test(test_describe_name_font),
    cmocka_unit_test(test_describe_text),
    cmocka_unit_test(test_describe_twins),
    cmocka_unit_test(test_describe_wifi_failure),
    cmocka_unit_test(test_describe_sim_state),
    cmocka_unit_test(test_describe_stamp),
    cmocka_unit_test(test_describe_when_days),
    cmocka_unit_test(test_describe_when_years),
    cmocka_unit_test(test_describe_when_months),
    cmocka_unit_test(test_describe_when_leap),
    cmocka_unit_test(test_describe_when_clocks),
    cmocka_unit_test(test_describe_when_misled),
    cmocka_unit_test(test_describe_stamp_week),
    cmocka_unit_test_teardown(test_describe_when_languages, english),
    cmocka_unit_test(test_describe_number),
    cmocka_unit_test(test_describe_days),
    cmocka_unit_test(test_describe_time_ok),
    cmocka_unit_test(test_describe_text_draws),
    cmocka_unit_test(test_describe_order),
  };

  slot(NULL);
  textdomain("pnut-ui");
  return cmocka_run_group_tests_name("ui_describe", tests, NULL, NULL);
}
