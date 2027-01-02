/****************************************************************************
 * pnut-os/src/ui/ui.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_UI_H
#define __PNUT_OS_UI_UI_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>
#include <pnut/language.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/board.pnut.h"
#include "pnut/haptics.pnut.h"
#include "pnut/motion.pnut.h"
#include "pnut/power.pnut.h"
#include "pnut/telephony.pnut.h"
#include "pnut/wifi.pnut.h"

#include "callscr.h"
#include "display.h"
#include "host.h"
#include "input.h"
#include "notif.h"
#include "perm.h"
#include "question.h"
#include "ring.h"
#include "status.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Screens on the stack, at most; a screen's options, at most */

#define UI_DEPTH    8
#define UI_OPTIONS  8

/* No option of a question's highlighted: until the owner moves to one */

#define UI_OPTIONS_NONE  0xff

/* Room on the stack past UI_DEPTH for the screens of layer 5 (RFC 0037):
 * a call's screen, the ringing screen under it, and the SIM PIN under
 * them, never refused for want of room
 */

#define UI_DEPTH_OVER  3

/* Room for an app's text as drawn, every byte perhaps \xNN (app.c): the
 * short texts (titles, lines, labels, values, up to 64 bytes), four at
 * once; the long one (a line of up to 192 bytes)
 */

/* The system UI's catalogues' domain (RFC 0017): pnut-ui.mo in a
 * language pack
 */

#define UI_DOMAIN      "pnut-ui"

/* The apps' timings (RFC 0037), in milliseconds, the defaults of
 * struct ui_times_s
 */

#define UI_TIME_WHO       1000    /* Service states names an app */
#define UI_TIME_OPENING   700     /* Nothing drawn, then "Opening" */
#define UI_TIME_OPEN      10000   /* Open after a Start */
#define UI_TIME_BUSY      3000    /* An answer owed, then Busy */
#define UI_TIME_HUNG      10000   /* ... then "isn't responding" */
#define UI_TIME_STALL     3000    /* Events that cannot be sent */
#define UI_TIME_STOP      3000    /* Stop's deadline (RFC 0008) */
#define UI_TIME_GATHER    1000    /* Updates nobody's key caused */
#define UI_TIME_SPACING   2000    /* ... drawn at most this often */
#define UI_TIME_PAUSE     2000    /* An Editor's text sent up after a
                                   * pause in typing, */
#define UI_TIME_SAVES     10000   /* ... at most this often */
#define UI_TIME_PRESS     10000   /* The owner's press in an app brings a
                                   * shake (Ui.Shake) */

/* A question over the screen takes no input while it is new: a key
 * pressed for the screen beneath as it comes never answers it.  New from
 * when the glass shows it: so long after the draw with it went to the
 * screen, a partial refresh or a full one (the e-paper's, about 0.7 s and
 * 1.0 s, after its driver's 20 ms wait for the rest of a burst)
 */

#define UI_ARMED_MS       500
#define UI_GLASS_MS       720
#define UI_GLASS_FULL_MS  1020

/* The phone shaken for a new key (scr_shake.c): Skip comes after so long
 * in a row without movement (RFC 0039)
 */

#define UI_SHAKE_STILL_MS  10000

/* A question's options, an app's answers, a full screen, the screen
 * beneath one gone, or the shake's Skip take no input before: not yet drawn
 */

#define UI_ARMED_UNDRAWN  UINT64_MAX

/* An app's Confirm with answers, in the options' frame (question.h): its
 * words, in from the sides, and between them
 */

#define UI_QUESTION_PAD   8
#define UI_QUESTION_GAP   3
#define UI_QUESTION_W     (UI_OPTIONS_W - 4 - 2 * UI_QUESTION_PAD)

#define UI_TEXTS       4
#define UI_TEXT_MAX    (64 * 4 + 1)
#define UI_TEXT_LONG   (192 * 4 + 1)

/* Told to a screen's status() beside status.h's: Wi-Fi's service came
 * (back), its state to read again; and all of it, as a screen comes back
 * on top
 */

#define UI_WIFI_SERVICE  0x10
#define UI_NOTIFS        0x20     /* Notifications' changed (notif.c) */
#define UI_STATUS_ALL    (STATUS_TEL | STATUS_WIFI | STATUS_TIME | \
                          STATUS_BATTERY | UI_WIFI_SERVICE | UI_NOTIFS)

/* What became of a notification opened in its app (scr_notif_opened) */

#define UI_OPENED_FAILED   0      /* It could not be: the centre says so */
#define UI_OPENED_SHOWN    1      /* Its screen on top */
#define UI_OPENED_STOPPED  2      /* The owner stopped it (the Busy's
                                   * keys, Home, another app's tap):
                                   * nothing said */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The apps' timings, in milliseconds (the UI_TIME_ defaults, which the
 * tests shorten)
 */

struct ui_times_s
{
  uint32_t who;
  uint32_t opening;
  uint32_t open;
  uint32_t busy;
  uint32_t hung;
  uint32_t stall;
  uint32_t stop;
  uint32_t gather;
  uint32_t spacing;
  uint32_t pause;                 /* 0: the default, as the next two */
  uint32_t saves;
  uint32_t press;
};

struct ui_config_s
{
  /* Board's service, which names the screen and the input devices
   * (RFC 0024); or NULL, and screen gives the frame (tests)
   */

  FAR const char *board;
  FAR const struct display_config_s *screen;

  FAR struct input_s *input;      /* Input, its own module */

  /* The device's: open the screen's framebuffer (fb_open), an input
   * device (input_dev_open).  NULL where there are none (tests).
   */

  CODE int (*open_screen)(FAR const char *path,
                          FAR struct display_config_s *config,
                          FAR size_t *len);
  CODE int (*open_input)(FAR struct input_s *in, FAR const char *path,
                         enum input_dev_kind_e kind);

  /* The virtual keyboard the developer shell's keys come through (RFC
   * 0027, Testing), opened beside Board's input devices; NULL: none
   */

  FAR const char *injected;

  /* The wall clock; NULL for time() (tests give a fixed one) */

  CODE time_t (*now)(void);

  /* Apps (RFC 0037): their manifests' folder, and Service states'
   * service, which names them; either NULL serves no apps
   */

  FAR const char *apps;
  FAR const char *services;

  /* The built-in apps' own files (RFC 0010), a folder for each by its id:
   * the pictures of its Boards; NULL: none
   */

  FAR const char *files;

  /* The apps' timings; who 0: all the defaults */

  struct ui_times_s times;

  /* The language packs' slot (#88); NULL: PNUT_LANGUAGE_DIR */

  FAR const char *locale;

  /* The font pack's choice, a file read once at the start (theme.h); NULL:
   * Pnut Pixel 13, and Settings › Font cannot change it
   */

  FAR const char *font;

  /* Notifications' service (RFC 0020), or NULL: none shown; arrivals
   * gathered for so long (0: NOTIF_GATHER_MS)
   */

  FAR const char *notifications;
  uint32_t notif_gather;

  /* The owner's answers to apps' permissions, the sheets' (perm.c): their
   * file, or NULL: kept for the run
   */

  FAR const char *perms;

  /* Time's alarms' service (pnut/alarms.proto), whose topic rings the
   * ringing screen; NULL: none
   */

  FAR const char *alarms;

  /* Telephony's service, whose call topic raises the call screen
   * (callscr.c); NULL: none
   */

  FAR const char *calls;

  /* A question over the screen (an app asked before it notifies) takes no
   * key or tap so long after it appears (0: UI_ARMED_MS)
   */

  uint32_t armed;

  /* The glass shows a draw so long after it went to the screen: a partial
   * one, a full one (0: UI_GLASS_MS, UI_GLASS_FULL_MS)
   */

  uint32_t glass;
  uint32_t glass_full;

  /* The shake's Skip after so long without movement (0:
   * UI_SHAKE_STILL_MS)
   */

  uint32_t still;

  /* Whether the owner is asked to shake the phone for a new key: only
   * where NuttX mixes the movement into its random numbers
   * (CONFIG_PNUT_UI_SHAKE).  If not, every shake ends NOT_SHOWN, at once.
   */

  bool shake;
};

/* The system UI (RFC 0019): its screens, on LVGL, on the program's loop.
 * It asks Board for the screen and the input devices, opens the screen
 * and hands the input devices to Input.
 */

struct screen_s;

/* A screen's options, open over it */

struct ui_options_s
{
  FAR struct screen_s *screen;
  CODE void (*chosen)(FAR struct screen_s *s, int index);
  FAR lv_obj_t *box;
  FAR lv_obj_t *shadow;
  FAR lv_obj_t *catcher;          /* Takes a tap outside them */
  FAR lv_obj_t *rows[UI_OPTIONS];
  char letters[UI_OPTIONS];       /* An option's command letter, or 0 */
  uint8_t count;
  uint8_t focus;                  /* Or UI_OPTIONS_NONE, a question's */

  /* Told when they close with nothing chosen: the owner's Back (or a
   * softkey, or a tap outside), or not (a change of screen, other options)
   */

  CODE void (*closed)(FAR struct screen_s *s, bool back);
  uint64_t armed;                 /* A question's: no input before (ms) */

  /* A question's own: that it is one; the options a person alone chooses,
   * a bit each; the header's title covered while the frame reaches it; and
   * what H lists, from the heap (NULL: nothing), its page over the
   * question while it is open
   */

  bool question;
  uint8_t by_hand;
  FAR lv_obj_t *cover;
  FAR char *list;
  FAR const char *list_heading;
  FAR const char *list_title;
  FAR lv_obj_t *list_box;
  FAR lv_obj_t *list_shadow;
  uint8_t page;
  uint8_t npages;
};

/* The phone shaken for a new key (scr_shake.c), one at a time: nothing
 * under way, Motion asked and nothing shown yet, its screen on the stack
 */

enum ui_shake_e
{
  UI_SHAKE_NONE = 0,
  UI_SHAKE_ASKING,
  UI_SHAKE_UP
};

/* Whoever asked for the shake told: that its screen comes (coming), or how
 * it ended (end, a UiShakeEnd), which is the last word, and the only one
 * where the screen is not shown
 */

typedef CODE void (*scr_shaken_t)(FAR struct ui_s *ui, FAR void *arg,
                                  bool coming, uint8_t end);

struct ui_shake_s
{
  FAR struct ui_s *ui;
  uint8_t state;                  /* A ui_shake_e */
  uint8_t key;                    /* A UiShakeFor */
  uint32_t over;                  /* The page that asked, its serial; 0: the
                                   * open app's screen */
  uint32_t serial;                /* The shake's own screen; 0: none yet */
  bool top;                       /* ... on top, seen by the owner */
  uint64_t until;                 /* Come under another, it is seen by then
                                   * (ms, monotonic) or goes; 0: it waits */
  scr_shaken_t told;
  FAR void *arg;

  /* Motion, from the asking to the end: a call out (asked) or its stream
   * open (on); the credit it could not be given yet
   */

  struct pnut_motion_client_s motion;
  bool connected;
  bool asked;
  bool on;
  uint16_t stream;
  uint16_t owed;
  uint64_t last;                  /* When it was last asked (ms,
                                   * monotonic) */
  FAR struct pnut_timer_s *again;
  FAR struct pnut_timer_s *wait;  /* Its first answer awaited; then, the
                                   * screen come under another, its being
                                   * seen */
  bool waited;                    /* ... longer, Motion not reached */

  /* The movement: in the streams before, in this one (ms); since when there
   * was none, when Motion last said something, and whether the phone moved
   * then (ms, monotonic); half of it in, Skip offered
   */

  uint32_t before;
  uint32_t moved;
  uint64_t quiet;
  uint64_t heard;
  bool moving;
  FAR struct pnut_timer_s *quiet_timer;
  bool half;
  bool skip;
  uint64_t armed;                 /* Skip takes nothing before (ms) */

  /* Haptics, for the buzz at the end: kept until it answered */

  struct pnut_haptics_client_s haptics;
  bool haptics_open;
  bool buzzing;
};

struct ui_s
{
  struct pnut_module_s module;    /* First: "ui" */
  struct ui_config_s config;
  struct display_s display;
  struct ui_status_s status;
  bool status_open;
  FAR struct screen_s *stack[UI_DEPTH + UI_DEPTH_OVER];
  uint8_t depth;
  struct ui_options_s options;    /* Open when box is not NULL */

  /* A full screen went (an alarm answered), or the shake was over: the
   * screen beneath takes no key or tap until the glass shows it and
   * UI_ARMED_MS more, ms (0: neither)
   */

  uint64_t armed;

  /* The screen refreshes one update at a time; one sent meanwhile waits,
   * and all those go in the next together: when the refresh running ends,
   * and the one waiting (0: none), ms
   */

  uint64_t panel_end;
  uint64_t panel_next;
  uint32_t serials;               /* The last screen's serial */
  struct pnut_wifi_client_s wifi; /* Shared by Wi-Fi's screens */
  bool wifi_open;
  struct pnut_telephony_client_s tel;   /* The SIM PIN screen's */
  bool tel_open;
  struct pnut_power_client_s power;     /* Settings › Language's */
  bool power_open;

  /* A language chosen, Power asked to restart: the choice to put back if
   * it cannot, whichever screen is shown then (RFC 0037: the device never
   * runs with a change saved but not in effect)
   */

  bool restarting;
  char lang_back[PNUT_LANGUAGE_MAX];
  bool pin_skipped;               /* Skipped until the SIM asks anew */
  struct host_s host;             /* Apps' connections */
  struct notif_s notif;           /* Notifications' banner, indicator */
  bool notif_open;
  struct perm_s perm;             /* The permission sheets */
  bool perm_open;
  struct ring_s ring;             /* Time's alarms, the ringing screen */
  bool ring_open;
  struct callscr_s calls;         /* Telephony's calls, the call screen */
  bool calls_open;
  struct ui_shake_s shake;        /* The phone shaken for a new key */
  bool host_open;

  /* An app's text as drawn: a template draws from these, one screen at a
   * time, and its labels keep their own copies
   */

  char texts[UI_TEXTS][UI_TEXT_MAX];
  char text_long[UI_TEXT_LONG];
  struct pnut_board_client_s board;
  FAR struct pnut_timer_s *retry; /* Asking Board again, once */
  bool board_open;
  bool shown;                     /* The screen is open */
  int fd;                         /* The framebuffer's, or -1 */
  FAR void *map;                  /* Its mapping, or NULL */
  size_t maplen;

  /* A person's own key or tap is being handled (ui_by_hand()) */

  bool by_hand;

  /* A Board's pixels on their way from the screen that goes to the one that
   * takes its place (tpl_board.c); NULL otherwise
   */

  FAR uint8_t *squares;
};

/* A kind of screen: what it builds, how it takes keys and taps on its
 * blocks (true: handled; else Back and the right softkey pop it), what it
 * does when the device's state changes, what it wipes as it goes.  A full
 * one is the system's own of layer 5 that takes every key (RFC 0037: the
 * ringing screen, a call's): over every other screen, which goes beneath
 * it and the others of layer 5 under it (ui_under()), and never under one
 * but another full one (a call's is over the ringing screen); Home and the
 * centre's keys are its own, Enter is its UI_ACT_ENTER (apart from E's
 * UI_ACT_OPEN), Enter and the middle softkey held its UI_ACT_HOLD
 * (keymap.h); a key or a tap is not taken while it is new, nor one
 * pressed before (ui_arm()).  One that is neither full nor a page of
 * Settings is named in ui.c, in g_ui_own or ui_owner(): a key that closed
 * it ends there, and does not repeat into the screen beneath.
 */

struct screen_class_s
{
  FAR const char *name;
  CODE void (*build)(FAR struct screen_s *s);
  CODE bool (*key)(FAR struct screen_s *s, uint8_t action, uint32_t ch);
  CODE void (*event)(FAR struct screen_s *s, uint16_t id);
  CODE void (*status)(FAR struct screen_s *s, uint8_t what);
  CODE void (*leave)(FAR struct screen_s *s);
  size_t size;                    /* Its state, zeroed */
  bool full;
};

/* A screen on the stack */

struct screen_s
{
  FAR const struct screen_class_s *cls;
  FAR struct ui_s *ui;
  FAR lv_obj_t *root;             /* LVGL's screen */
  FAR lv_obj_t *header;           /* Its header, if it has one */
  FAR const void *arg;            /* What it was opened with */
  uint16_t focus;                 /* The item focused (for tests) */
  uint32_t serial;                /* Its own, never reused: an answer that
                                   * comes after it went finds no screen */
  bool failed;                    /* No memory for what it shows */
  bool typing;                    /* A field of it has the keys */
  bool line;                      /* ... a Readout's line */
  bool board;                     /* ... a Board's line, */
  bool idle;                      /* ... with nothing typed in it */
  FAR void *state;                /* The class's, size bytes */
  uint64_t armed;                 /* A full one's: no input before (ms) */
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern const struct screen_class_s g_scr_home;
extern const struct screen_class_s g_scr_menu;
extern const struct screen_class_s g_scr_unavailable;
extern const struct screen_class_s g_scr_settings;
extern const struct screen_class_s g_scr_wifi;
extern const struct screen_class_s g_scr_join;
extern const struct screen_class_s g_scr_cell;
extern const struct screen_class_s g_scr_language; /* scr_language.c */
extern const struct screen_class_s g_scr_font;     /* scr_font.c */
extern const struct screen_class_s g_scr_pin;
extern const struct screen_class_s g_scr_app;     /* An app's (app.c) */
extern const struct screen_class_s g_scr_opening; /* scr_opening.c */
extern const struct screen_class_s g_scr_stopped; /* scr_opening.c */
extern const struct screen_class_s g_scr_failed;  /* scr_opening.c */
extern const struct screen_class_s g_scr_notifs;  /* scr_notif.c */
extern const struct screen_class_s g_scr_history; /* scr_notif.c */
extern const struct screen_class_s g_scr_shake;   /* scr_shake.c */

/* scr_notif_set.c's: Settings › Notifications, an app, a channel; Focus
 * modes
 */

extern const struct screen_class_s g_scr_notif_apps;
extern const struct screen_class_s g_scr_notif_app;
extern const struct screen_class_s g_scr_notif_chan;
extern const struct screen_class_s g_scr_focus;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

void ui_init(FAR struct ui_s *ui, FAR const struct ui_config_s *config);

/* Whether the system UI is handling a person's own key or tap now, as
 * Input says (input_by_hand()): a key of a real keyboard, a tap, or a key
 * a screen sends itself while a finger is on the glass (a touch held,
 * full.c's).  Not a key from the developer's shell (RFC 0027), and not
 * with nothing in hand: a timer, a draw, a key a screen sends with no key
 * or touch in hand, or no Input at all.  Every UiInput and UiText an app
 * gets says so (host_event_to()); the SIM PIN screen sends no code
 * without it.
 */

bool ui_by_hand(FAR const struct ui_s *ui);

/* The UI_TIME_ defaults */

void ui_times_default(FAR struct ui_times_s *t);

/* Open a screen on top of the stack, with what it shows; take it off (not
 * Home)
 */

int ui_push(FAR struct ui_s *ui, FAR const struct screen_class_s *cls,
            FAR const void *arg);
void ui_pop(FAR struct ui_s *ui);

/* Home (Alt and Backspace held outside a text field, RFC 0037): every
 * screen off down to Home, the open app kept warm, one opening cancelled;
 * never past the SIM PIN, which is answered first
 */

void ui_home(FAR struct ui_s *ui);
FAR struct screen_s *ui_top(FAR struct ui_s *ui);

/* Whether the top screen is one of layer 5 (RFC 0037), the SIM PIN or a
 * full one: a screen that comes meanwhile (an app's first, its opening)
 * goes beneath it, and beneath every other of layer 5 above it (a call's
 * screen over the ringing screen over the SIM PIN): at ui_under()
 */

bool ui_over(FAR struct ui_s *ui);
int ui_under(FAR struct ui_s *ui);

/* A full screen's content changed (another alarm rings, another call):
 * new again, no key or tap taken until the glass shows it and UI_ARMED_MS
 * more, nor one pressed before (input_forget()).  As one goes, the screen
 * beneath is new the same way (ui_s's armed): the glass still shows the
 * full one.
 */

void ui_arm(FAR struct screen_s *s);

/* A screen of the stack replaced, in its place, by a new one of a class
 * (shown if it is on top); a screen taken off wherever it is (not Home).
 * -ENOENT for a screen not on the stack; -ENOMEM with no memory for the new
 * one, and the old one stays as it was.
 */

int ui_replace(FAR struct ui_s *ui, FAR struct screen_s *old,
               FAR const struct screen_class_s *cls, FAR const void *arg);
void ui_remove(FAR struct ui_s *ui, FAR struct screen_s *s);

/* A new screen of a class put at an index of the stack, under those
 * above, and not shown (an app's screen beneath the SIM PIN); at the top,
 * or past it, it is pushed
 */

int ui_insert(FAR struct ui_s *ui, int index,
              FAR const struct screen_class_s *cls, FAR const void *arg);

/* A screen's options, over it (Proto-Options): W and S move, E, Enter and
 * the middle softkey choose, Back, the options' keys and a tap outside
 * close them.  chosen is told the index.  None over a full screen (an
 * alarm ringing): -EPERM.
 */

int ui_options(FAR struct screen_s *s, FAR const char * const *items,
               uint8_t count,
               CODE void (*chosen)(FAR struct screen_s *s, int index));

/* The same, each option with its command letter (lowercase, or 0 for
 * none), drawn at its right; the letter's key chooses it (RFC 0037)
 */

int ui_options_lettered(FAR struct screen_s *s,
                        FAR const char * const *items,
                        FAR const char *letters, uint8_t count,
                        CODE void (*chosen)(FAR struct screen_s *s,
                                            int index));
bool ui_options_open(FAR struct ui_s *ui);

/* A question over the screen (question.h): the options, lettered, under
 * its words.  None is highlighted as it opens, and Enter, E and the middle
 * softkey do nothing until one is: S comes to the first, W to the last.  A
 * letter or a tap chooses at once.  A key from the developer's shell
 * highlights none, and chooses none of the question's by_hand.  H lists
 * what the words only count; Back returns from there, and the question is
 * new again.  closed is told when they close with nothing chosen.
 */

int ui_options_asked(FAR struct screen_s *s,
                     FAR const struct ui_question_s *q,
                     FAR const char * const *items,
                     FAR const char *letters, uint8_t count,
                     CODE void (*chosen)(FAR struct screen_s *s, int index),
                     CODE void (*closed)(FAR struct screen_s *s, bool back));

/* What kept the system's questions back went (options, a screen of layer
 * 5, an app's own sheet or menu, its screen not up): those that wait,
 * notifications' and the permissions', are asked a moment later
 */

void ui_ask_waiting(FAR struct ui_s *ui);

/* The parts of a frame, its border inside: an app's Confirm's with answers
 * (app.c), the heading, as given, the title and the text at its top,
 * wrapped, and their height; and that one's and the options', a row at y,
 * with its letter (lowercase, 0 for none), and whether it is focused
 */

int32_t ui_question(FAR lv_obj_t *box, FAR const char *heading,
                    FAR const char *title, FAR const char *text);
FAR lv_obj_t *ui_option(FAR lv_obj_t *box, int32_t y, FAR const char *label,
                        char letter);
void ui_option_focus(FAR lv_obj_t *row, bool focused);

/* A screen's options closed, nothing chosen (a sheet comes over them):
 * from an app's request, never a key's or tap's handler, since they are
 * deleted at once
 */

void ui_options_shut(FAR struct ui_s *ui, FAR struct screen_s *s);

/* Lay the top screen out after it changed outside its key and tap
 * handlers (an answer, a timer), so that a tap finds its blocks
 */

void ui_place(FAR struct ui_s *ui);

/* The notifications' view changed (notif.c): the top screen's header
 * shows it, redrawn whole if full (an Urgent one)
 */

void ui_notes_changed(FAR struct ui_s *ui, bool full);

/* The notifications changed (notif.c): the top screen told, UI_NOTIFS */

void ui_notifs_changed(FAR struct ui_s *ui);

/* The centre's or the history's rows as text, a line each: a heading as
 * "# HEADING", a row as "lead|title|detail|time"; empty, its line (tests)
 */

void scr_notif_rows(FAR struct screen_s *s, FAR char *buf, size_t size);

/* An app started or brought back for a notification (host_start_notified()
 * gave HOST_LATER), how it went (UI_OPENED_): its first screen shown, the
 * notification dismissed and the centre it was opened from gone; or it
 * could not be, logged and the centre (if still there) saying so; or the
 * owner stopped it, on the UI's Busy (R37), with Home or another app's tap
 * (R55), and the notification simply stays
 */

void scr_notif_opened(FAR struct ui_s *ui, FAR const char *app,
                      uint32_t id, uint8_t how);

/* The owner asked to shake the phone before a key that has to last is made
 * (scr_shake.c, RFC 0039): key, a UiShakeFor that scr_shake_known() knows;
 * over, the serial of the page that asks, which its screen comes over, or 0
 * for the open app's.  told hears of it later, from the loop, never from
 * within: that the screen comes, then how it ended; or how it ended alone.
 * A page finds itself then with ui_find(): it may be gone.  until, for a
 * screen that comes under another (a call's): not seen by then (ms,
 * monotonic), it is cancelled; 0: it waits.  -EBUSY while there is one;
 * -EINVAL for a key not known; another error when it cannot be asked: told
 * hears nothing after an error.  In a build without the shake
 * (ui_config_s, shake) told hears NOT_SHOWN alone, from the loop too.
 */

bool scr_shake_known(int key);
int scr_shake(FAR struct ui_s *ui, int key, uint32_t over, uint64_t until,
              scr_shaken_t told, FAR void *arg);

/* Whoever asked with arg is gone, or behind: its shake is cancelled, its
 * screen off; and told so, or not
 */

void scr_shake_gone(FAR struct ui_s *ui, FAR const void *arg, bool tell);

/* Whether its screen is on top; ... and the phone moves, as far as is
 * known: no centre then; the stack changed (ui.c), which may have covered it
 * or brought it back; the UI stops
 */

bool scr_shake_shown(FAR struct ui_s *ui);
bool scr_shake_moving(FAR struct ui_s *ui);
void scr_shake_top(FAR struct ui_s *ui);
void scr_shake_stop(FAR struct ui_s *ui);

/* The screen of that serial, still on the stack; or NULL */

FAR struct screen_s *ui_find(FAR struct ui_s *ui, uint32_t serial);

/* Wi-Fi's client, connected the first time it is asked for; NULL if it
 * cannot be.  A call's answer finds its screen with ui_find().
 */

FAR struct pnut_wifi_client_s *ui_wifi(FAR struct ui_s *ui);
FAR struct pnut_telephony_client_s *ui_telephony(FAR struct ui_s *ui);
FAR struct pnut_power_client_s *ui_power(FAR struct ui_s *ui);

/* The language packs' slot */

FAR const char *ui_locale(FAR struct ui_s *ui);

/* The name of the language in use, in itself: English, or the pack's
 * (scr_language.c)
 */

void ui_language_name(FAR struct ui_s *ui, FAR char *name, size_t size);

/* Whether a text field of the screen has the keys (letters type): kept
 * with the screen, and given back to it when it is on top again
 */

void ui_typing(FAR struct screen_s *s, bool typing);

/* ... a Readout's line (RFC 0037): typing, and Alt and Backspace tapped
 * clear it (held, Home); ui_typing() makes typing plain again
 */

void ui_typing_line(FAR struct screen_s *s, bool line);

/* ... a Board's line (RFC 0037): Alt and Backspace the same, Alt+N the
 * notification centre; filled: it holds text.  Empty, the owner is not
 * typing, though the keys are its own: a banner shows, a permission's sheet
 * and a full refresh due come, as with no field.
 */

void ui_typing_board(FAR struct screen_s *s, bool typing, bool filled);

/* A screen's header, kept as the device's state is */

FAR lv_obj_t *ui_header(FAR struct screen_s *s, FAR const char *icon,
                        FAR const char *title);

/* The time now, local */

void ui_local(FAR struct ui_s *ui, FAR struct tm *tm);

#endif /* __PNUT_OS_UI_UI_H */
