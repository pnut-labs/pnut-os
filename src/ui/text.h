/****************************************************************************
 * pnut-os/src/ui/text.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_TEXT_H
#define __PNUT_OS_UI_TEXT_H

/* The system UI's text, English, all in one place, each marked for gettext
 * (RFC 0017), the English its id (tools/i18n.py finds the marks): _()
 * translates, N_() marks a string kept in a table, translated with _()
 * where it is drawn; NG_() a plural, C_() a text in a context (a month's
 * or a weekday's name, a date's pattern).  "·" is U+00B7.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifndef N_
#  define N_(s) s
#endif

#define _(s)          ui_tr(s)
#define NG_(s, p, n)  ui_trn(s, p, n)
#define C_(c, s)      ui_trc(c "\004" s, s)
#define NC_(c, s)     c "\004" s          /* Kept in a table: ui_trk() */

/* The middle dot between parts of a line */

#define UI_DOT                _(" \xc2\xb7 ")

/* Where a state is not known yet */

#define UI_T_UNKNOWN          _("\xe2\x80\x94")

/* Wi-Fi's line */

#define UI_T_OFF              _("Off")
#define UI_T_ON               _("On")
#define UI_T_JOINING          _("Joining")

/* The mobile network's line */

#define UI_T_MODEM_OFF        _("Modem off")
#define UI_T_MODEM_FAILED     _("Modem failed")
#define UI_T_NO_MODEM         _("No modem")
#define UI_T_STARTING         _("Starting")
#define UI_T_NO_SIM           _("No SIM")
#define UI_T_SIM_LOCKED       _("SIM locked")
#define UI_T_SIM_PUK          _("SIM needs its PUK")
#define UI_T_SIM_BLOCKED      _("SIM blocked")
#define UI_T_SIM_FAILED       _("SIM failed")
#define UI_T_SEARCHING        _("Searching")
#define UI_T_NO_NETWORK       _("No network")
#define UI_T_REFUSED          _("Network refused")
#define UI_T_LTE              _("LTE")
#define UI_T_GSM              _("GSM")
#define UI_T_NETWORK          _("Network")
#define UI_T_DATA_ON          _("data on")
#define UI_T_DATA_OFF         _("data off")
#define UI_T_DATA_CONNECTING  _("data connecting")
#define UI_T_DATA_FAILED      _("data failed")
#define UI_T_DATA_STANDBY     _("data on standby")

/* A network's strength */

#define UI_T_STRONG           _("strong")
#define UI_T_FAIR             _("fair")
#define UI_T_WEAK             _("weak")

/* The date (Tue, 22 Sep), a time stamp (22 Sep 14:05, a few days ago Tue
 * 14:05, 22 Sep 2025) and a day (22 Sep): patterns given the weekday's and
 * the month's short names (describe.c's tables) and the numbers in this
 * order, weekday, day, month, then the rest; a language putting the month
 * first needs CONFIG_LIBC_NUMBERED_ARGS for "%3$s"
 */

#define UI_T_DATE             C_("date", "%s, %d %s")
#define UI_T_STAMP_TIME       C_("stamp-time", "%d %s %02d:%02d")
#define UI_T_STAMP_WEEKDAY    C_("stamp-weekday", "%s %02d:%02d")
#define UI_T_STAMP_YEAR       C_("stamp-year", "%d %s %d")
#define UI_T_DAY              C_("day", "%d %s")
#define UI_T_DAY_YEAR         C_("day-year", "%s, %d %s %d")

/* A chart's day: its weekday's short name and its number; from the first
 * to the last, as a call's times (UI_T_CALL_SPAN)
 */

#define UI_T_WEEKDAY_DAY      C_("weekday-day", "%s %d")

/* The decimal sign of the language: "," in Polish and French.  Welcome
 * gives it to the apps too (host.c).
 */

#define UI_T_DECIMAL          C_("decimal-separator", ".")

/* A folder's line: FOLDER · 4 APPS */

#define UI_T_FOLDER_APPS(n)   NG_("FOLDER \xc2\xb7 %u APP", \
                              "FOLDER \xc2\xb7 %u APPS", n)

/* Placeholders */

#define UI_T_NOT_AVAILABLE    _("Not available yet")

/* Softkeys */

#define UI_T_OPEN             _("Open")
#define UI_T_SEND             _("Send")
#define UI_T_BACK             _("Back")
#define UI_T_OPTIONS          _("Options")
#define UI_T_MENU             _("Menu")
#define UI_T_CANCEL           _("Cancel")
#define UI_T_CLEAR            _("Clear")
#define UI_T_OPENING          _("Opening %s\xe2\x80\xa6")
#define UI_T_WAITING          _("Waiting for %s\xe2\x80\xa6")
#define UI_T_HUNG             _("%s isn\xe2\x80\x99t responding")
#define UI_T_HUNG_TEXT        _("Wait for it, or close it.")
#define UI_T_WAIT             _("Wait")
#define UI_T_CLOSE            _("Close")
#define UI_T_STOPPED          _("%s stopped working")
#define UI_T_TRY_AGAIN_Q      _("Try again?")
#define UI_T_TRY_AGAIN        _("Try again")
#define UI_T_OPEN_FAILED      _("Couldn\xe2\x80\x99t open %s")

/* The options' heading; an app's Confirm's (Cat-Confirm) */

#define UI_T_OPTIONS_HEAD     _("OPTIONS")
#define UI_T_CONFIRM_HEAD     _("CONFIRM")
#define UI_T_CHOICE_HEAD      _("CHOICE")

/* The header's view menu (Cat-List-View): its heading; Options › View */

#define UI_T_VIEWS_HEAD       _("SHOW")
#define UI_T_VIEW             _("View")

/* The Number sheet (Cat-Form-Number): its heading, its answer, the range
 * as its hint when the app gives none, and the keyboard's digits
 */

#define UI_T_NUMBER_HEAD      _("NUMBER")
#define UI_T_SET              _("Set")
#define UI_T_NUMBER_RANGE     _("Whole number, %lld to %lld")
#define UI_T_LETTERS_TYPE     _("letter keys type digits")

/* The Time sheet's hint (Cat-Time): the keys of the key map's steering */

#define UI_T_TIME_HINT        _("W / S change \xc2\xb7 A / D switch\n" \
                                "or type the digits")

/* The Date sheet's lines (Cat-Date, -Month, -Year), and its heading's
 * patterns: a month and its year; the twelve years shown
 */

#define UI_T_DATE_TAP         _("tap the month to jump")
#define UI_T_DATE_MONTHS      _("A / D, W / S move \xc2\xb7 " \
                                "Enter opens the month")
#define UI_T_DATE_YEARS       _("Or type the year \xc2\xb7 " \
                                "Enter opens its months")
#define UI_T_MONTH_YEAR       C_("month-year", "%s %u")
#define UI_T_YEARS            C_("years", "%u \xe2\x80\x93 %u")

/* Settings (Proto-Settings) */

#define UI_T_SETTINGS         _("Settings")
#define UI_T_WIFI             _("Wi-Fi")
#define UI_T_CELLULAR         _("Cellular")

/* Settings › Language (RFC 0037, #88).  A language's own name is never
 * translated: English's is here, a pack's comes with the pack.
 */

#define UI_T_LANGUAGE         _("Language")
#define UI_T_SELECT           _("Select")

/* A Form's own primary action (Cat-Form) */

#define UI_T_CHANGE           _("Change")
#define UI_T_ENGLISH          "English"
#define UI_T_LANG_RESTART     _("Restart in %s")
#define UI_T_FONT             _("Font")
#define UI_T_FONT_RESTART     _("Restart with %s")
#define UI_T_FONT_FAILED      _("Could not restart: the font stays")

/* Settings › Font: what each font pack draws in its own font (theme.c's
 * packs; Small, the Numerals' and big are the Pnut fonts' names)
 */

#define UI_T_FONT_ABOUT_PNUT   N_("13 px, Small 10, numerals \xc2\xb7 default")
#define UI_T_FONT_ABOUT_DINISH N_("13 px, large 16")
#define UI_T_FONT_ABOUT_TTYP0  N_("13 px, bold 15")
#define UI_T_LANG_NONE        _("No other language installed")
#define UI_T_RESTARTING       _("Restarting\xe2\x80\xa6")
#define UI_T_RESTART_FAILED   _("Could not restart: the language stays")

/* Wi-Fi (Set-WiFi, Set-WiFi-Join) */

#define UI_T_CONNECTED        _("Connected")
#define UI_T_NEARBY           _("Nearby")
#define UI_T_SCANNING         _("Nearby \xc2\xb7 scanning")
#define UI_T_SCANNED          _("Nearby \xc2\xb7 scanned %02d:%02d")
#define UI_T_SCAN_FAILED      _("Nearby \xc2\xb7 scan failed")
#define UI_T_NONE_NEARBY      _("Nearby \xc2\xb7 none in reach")
#define UI_T_SECURED          _("Secured")
#define UI_T_OPEN_NETWORK     C_("network", "Open")
#define UI_T_SAVED            _("saved")
#define UI_T_JOINING_DOTS     _("Joining\xe2\x80\xa6")
#define UI_T_SCAN_AGAIN       _("Scan again")
#define UI_T_LEAVE            _("Leave")
#define UI_T_FORGET           _("Forget")
#define UI_T_FORGET_YES       _("Yes, forget it")
#define UI_T_KEEP             _("No, keep it")
#define UI_T_SECURITY         _("Security")
#define UI_T_WPA              _("WPA2/WPA3-Personal")
#define UI_T_PASSWORD         _("Password")
#define UI_T_SHOW_PASSWORD    _("Show password")
#define UI_T_JOIN             _("Join")
#define UI_T_PASSWORD_LENGTH  _("The password: 8 to 63 characters")

/* Why Wi-Fi did not do what was asked (WifiError's codes) */

#define UI_T_WIFI_OFF         _("Wi-Fi is off")
#define UI_T_WIFI_NO_RADIO    _("The radio would not start")
#define UI_T_WIFI_NOT_FOUND   _("Not in reach")
#define UI_T_WIFI_REFUSED     _("Wrong password, or out of reach")
#define UI_T_WIFI_NO_ADDRESS  _("Joined, but no address given")
#define UI_T_WIFI_CANCELLED   _("Cancelled")
#define UI_T_WIFI_NO_ANSWER   _("Wi-Fi did not answer")
#define UI_T_WIFI_FAILED      _("Wi-Fi failed")

/* Cellular (Set-Cell) */

#define UI_T_MOBILE_DATA      _("Mobile data")
#define UI_T_ACCESS_POINT     _("Access point")
#define UI_T_MODEM            _("Modem")
#define UI_T_NETWORK_ROW      _("Network")
#define UI_T_SIGNAL           _("Signal")
#define UI_T_SIM              _("SIM")
#define UI_T_SIM_READY        _("Ready")
#define UI_T_HOME_NETWORK     _("home network")
#define UI_T_ROAMING          _("roaming")
#define UI_T_BARS             _("%u of 4")
#define UI_T_DBM              _("%d dBm")
#define UI_T_APN_BAD          _("Letters, digits, dots, hyphens and " \
                                 "underscores only")
#define UI_T_NOT_SAVED        _("Not saved: Settings did not take it")

/* The SIM PIN (Proto-SIM-PIN); the heads in capitals, as drawn */

#define UI_T_SIM_PIN_TITLE    _("SIM PIN")
#define UI_T_SIM_PIN_HEAD     _("SIM \xc2\xb7 ENTER PIN")
#define UI_T_SIM_PUK_HEAD     _("SIM \xc2\xb7 ENTER PUK")
#define UI_T_SIM_NEW_PIN_HEAD _("SIM \xc2\xb7 NEW PIN")
#define UI_T_TRIES_LEFT       _("Tries left")
#define UI_T_TRIES_PIN        _("%u of 3")
#define UI_T_TRIES_PUK        _("%u of 10")
#define UI_T_LETTER_DIGITS    _("Letter keys type digits")
#define UI_T_LETTER_DIGITS_Q20 _("W E R \xe2\x86\x92 1 2 3")
#define UI_T_PIN_LENGTH       _("The PIN: 4 to 8 digits")
#define UI_T_PUK_LENGTH       _("The PUK: 8 digits")
#define UI_T_WRONG_PIN        _("Wrong PIN")
#define UI_T_WRONG_PUK        _("Wrong PUK")
#define UI_T_PIN_NOTE         _("Skip goes on without the SIM: no mobile " \
                                 "network or data. Turning the modem off " \
                                 "and on in Cellular asks again.")
#define UI_T_OK               _("OK")
#define UI_T_SKIP             _("Skip")

/* Why Telephony did not take a code (TelephonyError's codes) */

#define UI_T_TEL_NO_MODEM     _("The modem is not on")
#define UI_T_TEL_BUSY         _("Telephony is busy: try again")
#define UI_T_TEL_NO_ANSWER    _("Telephony did not answer")
#define UI_T_TEL_FAILED       _("Telephony failed")

/* Notifications (Cat-Notifications, Cat-Notify) */

#define UI_T_NOTIFICATIONS    _("Notifications")
#define UI_T_NOTIF_NONE       _("No notifications")
#define UI_T_NOTIF_PRIVATE    _("Private notification")
#define UI_T_CLEAR_ALL        _("Clear all")
#define UI_T_HISTORY          _("History")
#define UI_T_CLEAR_HISTORY    _("Clear history")
#define UI_T_CLEAR_HISTORY_YES  _("Yes, clear it")

/* The system's permission sheets (perm.c): what an app wants to use, the
 * sentence that its own reasons end, a list under it ("Notes wants to use
 * the internet for:").  A sentence each, whole, since a language may
 * change the words around the permission's name.  Notifications without a
 * reason: the app's manifest gives none.  Then the system's own words:
 * the internet's hosts (RFC 0015), or those there is room for and, on a
 * line of its own, how many more, then a list of all under a title of its
 * own; and while apps' connections are plain HTTP, that they are not
 * encrypted; how rough the location is (RFC 0035).  Polish: the reasons are
 * infinitives after "aby:", French ones after "pour :" (the app's own
 * catalogue has them).
 */

#define UI_T_PERMISSION_HEAD  _("PERMISSION")
#define UI_T_NET_FOR          _("%s wants to use the internet for:")
#define UI_T_LOC_FOR          _("%s wants to use your rough location for:")
#define UI_T_NOTIFY_FOR       _("%s wants to use notifications for:")
#define UI_T_NOTIFY_WANTS     _("%s wants to use notifications")
#define UI_T_PERM_LATER       _("You can change each kind later in Settings.")
#define UI_T_NET_ONLY         _("Only %s.")
#define UI_T_NET_SOME         _("Only %s")
#define UI_T_NET_MORE(n)      NG_("and %u more", "and %u more", (n))
#define UI_T_NET_THESE        _("Only these sites:")
#define UI_T_NET_ANY          _("Any site on the internet.")
#define UI_T_NET_PLAIN        _("Not encrypted: your network can see it.")
#define UI_T_LOC_ROUGH        _("To a few km, with no height, only while " \
                                "it is on screen.")
#define UI_T_ALLOW            _("Allow")
#define UI_T_ALLOW_QUIETLY    _("Allow quietly")
#define UI_T_DONT_ALLOW       _("Don\xe2\x80\x99t allow")

/* Settings › Notifications, an app, a channel (Set-Notif, -App,
 * -Channel); Focus modes (Set-Focus)
 */

#define UI_T_PERMISSION       _("Permission")
#define UI_T_CHANNELS         _("Channels")
#define UI_T_IMPORTANCE       _("Importance")
#define UI_T_ANSWER_ALLOWED   _("Allowed")
#define UI_T_ANSWER_QUIETLY   _("Allowed quietly")
#define UI_T_ANSWER_QUIETLY_SHORT  C_("answer", "Quietly")
#define UI_T_ANSWER_ASK       _("Not asked")
#define UI_T_PERM_ALLOWED     C_("permission", "Allowed")
#define UI_T_PERM_DENIED      C_("permission", "Not allowed")
#define UI_T_PERM_NOT_KEPT    _("Not saved: holds until the phone restarts")
#define UI_T_INTERNET         _("Internet")
#define UI_T_LOCATION         _("Location")
#define UI_T_RESET_LEVEL      _("Reset to the app\xe2\x80\x99s level")
#define UI_T_FOCUS_MODES      _("Focus modes")
#define UI_T_DND              _("Do not disturb")
#define UI_T_DND_DETAIL       _("Everything waits in the centre")

/* The Editor (Cat-Editor): its keys, under the text; a key refused */

#define UI_T_EDITOR_KEYS      _("Sym+W A S D move \xc2\xb7 Sym+E done")
#define UI_T_EDITOR_FULL      _("Full: 32 KB at most")

/* The phone shaken for a new key (scr_shake.c, RFC 0039): the header's title
 * and why, for each key an app may name (UiShakeFor), kept in a table; what
 * to do; the line under the bar, at first, from half on, and after ten
 * seconds without movement; its middle softkey, whose word the last of
 * these lines names
 */

#define UI_T_SHAKE_IDENTITY   N_("New identity")
#define UI_T_SHAKE_KEY        N_("New key")
#define UI_T_SHAKE_PASSWORD   N_("New password")
#define UI_T_SHAKE_WHY_IDENTITY  N_("Other phones know you by your " \
                                    "identity. It is made now, and " \
                                    "shaking makes it harder to guess.")
#define UI_T_SHAKE_WHY_KEY       N_("Your new key is made now, and " \
                                    "shaking makes it harder to guess.")
#define UI_T_SHAKE_WHY_PASSWORD  N_("Your new password is made now, and " \
                                    "shaking makes it harder to guess.")
#define UI_T_SHAKE_HEAD       _("Shake the phone")
#define UI_T_SHAKE_ASKS       _("A few seconds are enough.")
#define UI_T_SHAKE_HALF       _("Half done. Keep shaking.")
#define UI_T_SHAKE_STILL      _("No movement felt now. Can\xe2\x80\x99t " \
                                 "shake it? Skip: the phone can do it alone.")
#define UI_T_SHAKE_SKIP       C_("shake", "Skip")

/* An alarm ringing (Clock-Ringing): what rings, before its label; how to
 * answer it, with a snooze left or none, or a timer's (clock.md, Timer
 * ringing); the softkeys
 */

#define UI_T_RING_ALARM       _("Alarm")
#define UI_T_RING_TIMER       _("Timer")
#define UI_T_RING_HOW         _("Snooze: any key or tap. Stop: hold " \
                                 "Enter or the softkey, so a sleepy " \
                                 "press doesn\xe2\x80\x99t end it.")
#define UI_T_RING_HOW_STOP    _("Stop: hold Enter or the softkey.")
#define UI_T_RING_HOW_TIMER   _("Stop: any key or tap.")
#define UI_T_RING_HOW_PLUS    _("+1 min: the left softkey. Stop: any " \
                                "other key or tap.")
#define UI_T_PLUS_MINUTE      _("+1 min")
#define UI_T_SNOOZE           _("Snooze")
#define UI_T_HOLD             _("Hold")
#define UI_T_STOP             _("Stop")

/* A call (T15, PH17, PH18, PH6): the header's title, ringing here and
 * in a call; the label over the name, as the call stands; the name when
 * the number is withheld; the line under the number, dialled and ringing
 * there, and once answered ("Started 14:05 · 2 min": the time it was
 * answered, then how long); the softkeys; the tiles (PH6), their names,
 * a value not there yet (Hold before the call is answered), the volume in
 * fives; the keypad over a call (PH21): its softkey, the line by the
 * number, the heading over the tones and how they are typed; Call ended
 * (PH19): how it ended, or why it never connected, and when ("14:05 –
 * 14:09")
 */

#define UI_T_CALL_INCOMING    _("Incoming call")
#define UI_T_CALL             C_("call", "Call")
#define UI_T_CALL_CELLULAR    _("Cellular")
#define UI_T_CALL_DIALING     _("Calling \xc2\xb7 cellular")
#define UI_T_CALL_ALERTING    _("Ringing \xc2\xb7 cellular")
#define UI_T_CALL_ACTIVE      _("In a call \xc2\xb7 cellular")
#define UI_T_CALL_PRIVATE     _("Private number")
#define UI_T_CALL_CALLING     _("Calling\xe2\x80\xa6")
#define UI_T_CALL_RINGING     _("Ringing\xe2\x80\xa6")
#define UI_T_CALL_STARTED     _("Started %s")
#define UI_T_CALL_UNDER       _("under 1 min")
#define UI_T_CALL_MINUTES     _("%u min")
#define UI_T_CALL_HOURS       _("%u h %u min")
#define UI_T_ANSWER           _("Answer")
#define UI_T_DECLINE          _("Decline")
#define UI_T_END              _("End")
#define UI_T_MUTE             _("Mute")
#define UI_T_VOLUME           _("Volume")
#define UI_T_CALL_HOLD        C_("call", "Hold")
#define UI_T_NOT_YET          _("Not yet")
#define UI_T_CALL_STEPS       _("%u / 5")
#define UI_T_HIDE             _("Hide")
#define UI_T_IN_A_CALL        _("in a call")
#define UI_T_TONES_SENT       _("Tones sent")
#define UI_T_TONES_HOW        _("letter keys send digits")
#define UI_T_CALL_ENDED       _("Call ended \xc2\xb7 cellular")
#define UI_T_CALL_BUSY        _("Busy \xc2\xb7 cellular")
#define UI_T_CALL_NO_ANSWER   _("No answer \xc2\xb7 cellular")
#define UI_T_CALL_FAILED      _("Call failed \xc2\xb7 cellular")
#define UI_T_CALL_SPAN        _("%s \xe2\x80\x93 %s")

/* A Month's events (Cal-Month): one of the whole day, in the time's
 * column (36 px: six letters a line, two lines), in capitals as drawn
 */

#define UI_T_ALL_DAY          _("ALL DAY")

/* ... and the day focused, over them, as UI_T_DATE's names and numbers
 * (Cal-Month: "Thu 24 Sep", drawn in capitals)
 */

#define UI_T_DAY_HEAD         C_("day-heading", "%s %d %s")

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* gettext's, in the system UI's domain (UI_DOMAIN), or the English where
 * there is no translation (or no gettext, as in the tests).  The compiler
 * checks a format's arguments against the English; tools/i18n.py checks a
 * translation's against the English.
 */

FAR const char *ui_tr(FAR const char *s) format_like(1);
FAR const char *ui_trn(FAR const char *s, FAR const char *p, uint32_t n)
  format_like(1) format_like(2);
FAR const char *ui_trc(FAR const char *key, FAR const char *s)
  format_like(2);
FAR const char *ui_trk(FAR const char *key);

/* An app's own words, from its manifest, in its own catalogue (RFC 0017):
 * the English where it has none.  Its name is shown by app_name().
 */

FAR const char *ui_trd(FAR const char *app, FAR const char *s);

#endif /* __PNUT_OS_UI_TEXT_H */
