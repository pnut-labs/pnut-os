/****************************************************************************
 * pnut-os/src/ui/apptpl.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_APPTPL_H
#define __PNUT_OS_UI_APPTPL_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <lvgl/lvgl.h>
#include <pnut/compiler.h>

#include "pnut/ui.pb.h"

#include "applist.h"
#include "blocks.h"
#include "chart.h"
#include "list.h"
#include "pictures.h"
#include "squares.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An app's options, at most (ui.proto); its texts as drawn go in ui.h's
 * UI_TEXT_MAX and UI_TEXT_LONG
 */

#define APP_OPTIONS    8

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The List template's state: on a list with rows of their own action
 * (UiRow.acts), whether the row focused has none, so that the middle
 * softkey names Open
 */

struct tpl_list_s
{
  struct applist_s list;
  FAR lv_obj_t *rows[APPLIST_PER_PAGE];   /* The page's, reused */
  bool opens;
};

/* The Detail template's: its headline, its chart, and its items, in a
 * column that scrolls; an item's block is numbered by its index + 1 when
 * the app numbered the item, the chart's by TPL_DETAIL_CHART + 1, past
 * theirs; a level's value and max as drawn (max 0: not a level); whether
 * the owner moved the chart's window since the Show; the headline's block
 * (NULL: none), whether its value is a time, and that time
 */

#define TPL_DETAIL_ITEMS \
  (sizeof(((FAR pnut_ui_detail_t *)0)->items) / \
   sizeof(((FAR pnut_ui_detail_t *)0)->items[0]))
#define TPL_DETAIL_CHART  ((int)TPL_DETAIL_ITEMS)

struct tpl_detail_s
{
  struct list_s list;
  uint32_t ids[TPL_DETAIL_ITEMS + 1];
  uint8_t values[TPL_DETAIL_ITEMS + 1];
  uint8_t maxes[TPL_DETAIL_ITEMS + 1];
  uint8_t count;
  bool headed;                    /* A headline, or a chart, on top */
  bool moved;
  FAR lv_obj_t *head;
  bool timed;
  int64_t at;
  struct chart_s chart;           /* No block: none */
};

/* A Busy's parts, on its screen or its sheet: the heading, the bar of
 * TPL_BUSY_STEPS steps (hidden without progress), the line
 */

#define TPL_BUSY_STEPS  10

struct tpl_busy_s
{
  FAR lv_obj_t *heading;
  FAR lv_obj_t *bar;
  FAR lv_obj_t *steps[TPL_BUSY_STEPS];
  FAR lv_obj_t *text;
};

/* The Conversation's (Cat-Conversation): its bubbles' columns, oldest
 * first, their ids, which have a sender's name over them; the bubble
 * focused, or -1 for the composer; whether older bubbles may be asked,
 * and are; whether newer ones were dropped for them; the composer's field
 * over a draft from the heap, its hint, its live echo
 */

#define TPL_CONV_KEPT  30

struct tpl_conv_s
{
  FAR lv_obj_t *box;
  FAR lv_obj_t *items[TPL_CONV_KEPT];
  uint32_t ids[TPL_CONV_KEPT];
  uint32_t froms;
  int8_t count;
  int8_t focus;
  bool more;
  bool asked;
  bool newer;
  bool has_field;
  bool live;
  bool typed;                     /* Since the last echo */
  struct block_text_s field;
  FAR char *draft;
  char placeholder[sizeof(((FAR pnut_ui_field_t *)0)->placeholder)];
  FAR lv_obj_t *hint;
  FAR struct pnut_timer_s *echo;
};

/* The Form's (Cat-Form): its rows as the app last gave them, their blocks'
 * ids their index + 1; the text row being typed, or -1, and the field
 * typed over its box's label
 */

#define TPL_FORM_ROWS \
  (sizeof(((FAR pnut_ui_form_t *)0)->rows) / \
   sizeof(((FAR pnut_ui_form_t *)0)->rows[0]))

struct tpl_form_s
{
  struct list_s list;
  pnut_ui_form_row_t rows[TPL_FORM_ROWS];
  uint8_t count;
  int8_t editing;
  struct block_field_s field;
};

/* Choice's (Cat-Choice), on its screen or its sheet: its items' rows,
 * their blocks' ids base + their index + 1 (a sheet's apart from the
 * screen's beneath), the items' ids by index
 */

#define TPL_CHOICE_ITEMS \
  (sizeof(((FAR pnut_ui_choice_t *)0)->items) / \
   sizeof(((FAR pnut_ui_choice_t *)0)->items[0]))

struct tpl_choice_s
{
  struct list_s list;
  uint32_t ids[TPL_CHOICE_ITEMS];
  uint16_t base;
  uint8_t count;
};

#define TPL_CHOICE_SHEET  0x100   /* A sheet's rows' first block id - 1 */

/* The Editor's (Cat-Editor; Note-Edit, Note-Read): its text, up to
 * TPL_EDITOR_MAX bytes, in LVGL's text area when typed, in a label paged
 * through when read; the line under it.  The text comes in chunks (Text)
 * into buf, from the heap, until got reaches size; then it is shown, and
 * buf goes.  Typed into since the Show (edited), since it was last sent up
 * (dirty); when it was (ms); the pause after typing, or, live, the time to
 * the next echo; the app's line, and
 * whether the line says the text is full.  Read-only: the page shown, the
 * pages, a page's height.
 */

#define TPL_EDITOR_MAX    32768
#define TPL_EDITOR_CHUNK \
  sizeof(((FAR pnut_ui_text_request_t *)0)->text.bytes)
#define TPL_EDITOR_END    UINT32_MAX    /* The cursor at the end */

struct tpl_editor_s
{
  FAR lv_obj_t *area;             /* The text area, or the pages' box */
  FAR lv_obj_t *text;             /* Read-only: the text's label */
  FAR lv_obj_t *line;
  FAR char *buf;
  uint32_t size;
  uint32_t got;
  uint32_t start;                 /* The cursor's byte offset, or
                                   * TPL_EDITOR_END */
  bool loaded;
  bool read_only;
  bool required;
  bool live;                      /* Sent up as it is typed */
  bool app_off;                   /* The app's primary action off */
  bool edited;
  bool dirty;
  bool full;
  uint64_t sent;
  FAR struct pnut_timer_s *pause;
  char app_line[sizeof(((FAR pnut_ui_editor_t *)0)->line)];
  uint16_t page;
  uint16_t pages;
  int32_t page_h;
};

/* A Readout's (CA1, PH1): its typed line, in a buffer of its own, with
 * what it takes, its characters at most, its live echo; its touch keys and
 * its rows as the app last gave them; the row focused (-1: none) and how
 * many rows fit; whether the typed line is the large one (no result,
 * PH1); its parts drawn in area, made again on an Update
 */

#define TPL_READOUT_TYPED \
  sizeof(((FAR pnut_ui_readout_t *)0)->typed)
#define TPL_READOUT_LINES \
  (sizeof(((FAR pnut_ui_readout_t *)0)->lines) / \
   sizeof(((FAR pnut_ui_readout_t *)0)->lines[0]))
#define TPL_READOUT_ROWS \
  (sizeof(((FAR pnut_ui_readout_t *)0)->rows) / \
   sizeof(((FAR pnut_ui_readout_t *)0)->rows[0]))
#define TPL_READOUT_KEYS \
  (sizeof(((FAR pnut_ui_readout_t *)0)->keys) / \
   sizeof(((FAR pnut_ui_readout_t *)0)->keys[0]))

struct tpl_readout_s
{
  char typed[TPL_READOUT_TYPED];
  uint16_t len;                   /* Bytes */
  uint8_t chars;
  uint8_t max;
  char accept[sizeof(((FAR pnut_ui_readout_t *)0)->accept)];
  bool live;
  bool typing;                    /* Typed since the last echo */
  bool edited;                    /* ... since the line was submitted */
  bool big;
  bool group;                     /* Digits alone drawn in threes */
  FAR struct pnut_timer_s *echo;
  pnut_ui_readout_key_t keys[TPL_READOUT_KEYS];
  uint8_t nkeys;
  uint32_t ids[TPL_READOUT_ROWS];
  bool holds[TPL_READOUT_ROWS];   /* A row submitted only by Enter or F2
                                   * held, as the app asks, until the
                                   * next edit */
  uint8_t nrows;
  uint8_t fit;                    /* Rows shown */
  int8_t focus;
  FAR lv_obj_t *area;
  FAR lv_obj_t *upper;            /* The history, typed and large lines */
  FAR lv_obj_t *lines[TPL_READOUT_LINES];
  FAR lv_obj_t *line;             /* The typed line: its text, the caret */
  FAR lv_obj_t *text;
  FAR lv_obj_t *caret;
  FAR lv_obj_t *result;
  FAR lv_obj_t *note;
  FAR lv_obj_t *box;              /* The rows' */
  FAR lv_obj_t *rows[TPL_READOUT_ROWS];
};

/* The one sheet over the app's screen (RFC 0037, layer 3), with its own
 * screen id: a Confirm, a Busy, a Choice, a picker; the screen's softkeys
 * hidden under its own
 */

#define APP_ANSWERS \
  (sizeof(((FAR pnut_ui_confirm_t *)0)->answers) / \
   sizeof(((FAR pnut_ui_confirm_t *)0)->answers[0]))
#define APP_ANSWER_ID     0x100   /* The first answer's row's block id */

enum app_sheet_kind_e
{
  APP_SHEET_CONFIRM = 0,
  APP_SHEET_ANSWERS,              /* A Confirm with answers of its own */
  APP_SHEET_BUSY,
  APP_SHEET_CHOICE,
  APP_SHEET_NUMBER,
  APP_SHEET_TIME,                 /* Over the whole screen, as its board */
  APP_SHEET_DATE                  /* ... the same */
};

/* A Time sheet's (Cat-Time): the hours and the minutes, the part changed
 * (0 the hours), whether a first digit was typed into it; their boxes
 */

struct tpl_time_s
{
  uint8_t value[2];
  uint8_t part;
  bool typed;
  FAR lv_obj_t *boxes[2];
  FAR lv_obj_t *labels[2];
};

/* A Date sheet's (Cat-Date, -Month, -Year): the day chosen so far; the
 * view; the focus on the bar's name; the months' year and month at the
 * cursor, the years' first and the one at the cursor, a year being typed;
 * today; the area drawn on
 */

enum tpl_date_view_e
{
  TPL_DATE_DAYS = 0,
  TPL_DATE_MONTHS,
  TPL_DATE_YEARS
};

struct tpl_date_s
{
  uint16_t year;
  uint8_t month;
  uint8_t day;
  uint8_t view;
  bool head;
  uint16_t myear;
  uint8_t mmonth;
  uint16_t first;
  uint16_t ypick;
  uint16_t typed;
  uint8_t ntyped;
  uint16_t today_year;
  uint8_t today_month;
  uint8_t today_day;
  FAR lv_obj_t *area;
};

/* The Month's (Cal-Month): the day focused and today, as a Date sheet's;
 * the month's marks as the app last gave them, each day's dots and bar;
 * its day's events' ids, by their rows; a move told (DAY_FOCUSED) and not
 * answered, and the day told last; its parts
 */

#define TPL_MONTH_DAYS    31
#define TPL_MONTH_EVENTS \
  (sizeof(((FAR pnut_ui_month_t *)0)->events) / \
   sizeof(((FAR pnut_ui_month_t *)0)->events[0]))

struct tpl_month_s
{
  struct tpl_date_s date;
  uint8_t dots[TPL_MONTH_DAYS];
  uint8_t bars[TPL_MONTH_DAYS];
  uint32_t ids[TPL_MONTH_EVENTS];
  bool asked;
  pnut_ui_day_t told;
  FAR lv_obj_t *grid;
  FAR lv_obj_t *cells[TPL_MONTH_DAYS];
  FAR lv_obj_t *heading;
  FAR lv_obj_t *count;
  FAR lv_obj_t *events;
  uint8_t weeks;
};

/* The Grid's (UiGrid): its size, each cell's style as drawn (0xff: none
 * yet); a move told (MOVE) and not answered, and the last one made
 * meanwhile (its direction, 0: none); a cell's side and the gap between
 * cells, the board's place in the area (px); where a touch was pressed;
 * its parts
 */

#define TPL_GRID_SIDE     8
#define TPL_GRID_CELLS    (TPL_GRID_SIDE * TPL_GRID_SIDE)

struct tpl_grid_s
{
  uint8_t rows;
  uint8_t columns;
  uint8_t styles[TPL_GRID_CELLS];
  bool asked;
  uint8_t pending;
  bool pressed;
  int16_t side;
  int16_t gap;
  int16_t x;
  int16_t y;
  lv_point_t press;
  FAR lv_obj_t *area;
  FAR lv_obj_t *status;
  FAR lv_obj_t *board;
  FAR lv_obj_t *cells[TPL_GRID_CELLS];
};

/* The Board's (UiBoard): the board as the app last gave it, made whole (a
 * letter and marks for every square), and a second one to make the next in
 * and compare; its pixels, and the image LVGL draws of them; the pictures;
 * the labels' characters; the cursor's square and whether it shows.
 *
 * What was told the app and is not answered, its serial (0: none), what it
 * is, and until when its answer is in time for a full refresh due; those
 * that wait, the first the next to go: squares, up to TPL_BOARD_WAITING,
 * and of the typed line its text, all of it as it stands when it goes, and
 * a text submitted, one of each at most.
 */

#define TPL_BOARD_SQUARES  (SQUARES_SIDE * SQUARES_SIDE)
#define TPL_BOARD_WAITING  8
#define TPL_BOARD_ACTS     (TPL_BOARD_WAITING + 2)
#define TPL_BOARD_TYPED    16     /* The characters typed, at most */

enum tpl_board_act_e
{
  TPL_BOARD_SQUARE = 0,           /* A square chosen, or a drag */
  TPL_BOARD_LIVE,                 /* The line's text, as it is typed */
  TPL_BOARD_SUBMIT                /* ... submitted */
};

struct tpl_board_act_s
{
  uint8_t kind;                   /* enum tpl_board_act_e */
  uint8_t from;                   /* A drag's, from 1; 0: a square chosen */
  uint8_t square;                 /* From 1; of a text submitted, how many
                                   * characters it had then */
  bool by_hand;                   /* A person's own key or touch made it */
};

/* The typed line: what is typed, and how many of its first characters are
 * of the text last told the app, which it may take off (UiBoard's clear) by
 * the serial that was told under; whether the owner has cut into that text
 * since
 */

struct tpl_board_typed_s
{
  char text[TPL_BOARD_TYPED + 1];
  uint8_t len;
  uint8_t told;
  bool cut;
  uint32_t serial;
};

struct tpl_board_s
{
  pnut_ui_board_t in;
  pnut_ui_board_t next;
  struct squares_s squares;
  lv_image_dsc_t image;
  FAR struct pictures_s *set;
  bool keep;                      /* It keeps its colours: the squares are
                                   * ink on paper in any theme */
  uint32_t row_labels[SQUARES_SIDE];
  uint32_t column_labels[SQUARES_SIDE];
  uint8_t cursor;                 /* From 0 */
  bool shown;
  char accept[sizeof(((FAR pnut_ui_board_t *)0)->accept)];
  uint8_t max;                    /* What the line takes ("": there is */
  struct tpl_board_typed_s typed; /* none), and what is typed in it */
  uint32_t asked;
  uint8_t sent;                   /* enum tpl_board_act_e */
  uint64_t answer_by;
  struct tpl_board_act_s waiting[TPL_BOARD_ACTS];
  uint8_t nwaiting;
  bool pressed;                   /* A finger down on the squares: where, */
  lv_point_t press;
  struct tpl_board_act_s drag;    /* ... and what it dragged, let go */
  FAR lv_obj_t *area;
  FAR lv_obj_t *pic;
  FAR lv_obj_t *line;
  FAR lv_obj_t *chip;             /* What is typed */
  FAR lv_obj_t *left;
  FAR lv_obj_t *icon;
  FAR lv_obj_t *after;
  FAR lv_obj_t *right;
};

/* What a Board keeps when the app shows the same screen again: its cursor;
 * what is typed, if it had a line; and, when that Show answers what was
 * told, those that wait, and whether the answer may bring a full refresh
 * due
 */

struct tpl_board_keep_s
{
  uint8_t cursor;
  bool shown;
  bool line;
  struct tpl_board_typed_s typed;
  bool answered;
  bool counts;
  uint64_t answer_by;
  struct tpl_board_act_s waiting[TPL_BOARD_ACTS];
  uint8_t nwaiting;
};

/* What a key or a tap did to a Date sheet */

#define TPL_DATE_OTHER   0        /* Not its own: Cancel, Back from days */
#define TPL_DATE_TAKEN   1
#define TPL_DATE_CHOSEN  2        /* A day chosen */

/* A Number sheet's (Cat-Form-Number): the digits typed, the range; the
 * value as its box shows it when cut at its start
 */

#define TPL_NUMBER_MAX  20        /* Characters typed: a minus, 19 digits */

struct tpl_number_s
{
  struct block_field_s field;
  char cut[TPL_NUMBER_MAX + 4];   /* The minus, an ellipsis, the end */
  int64_t min;
  int64_t max;
};

/* What a Confirm with answers asks, as the app said it */

struct app_asked_s
{
  uint32_t focus;
  pnut_ui_confirm_t confirm;
};

struct app_sheet_s
{
  uint32_t screen;                /* Its id; 0: none open */
  uint8_t kind;                   /* enum app_sheet_kind_e */
  bool cancel;                    /* A Busy the owner may cancel */
  char confirm[sizeof(((FAR pnut_ui_confirm_t *)0)->confirm)];
  FAR lv_obj_t *shadow;
  FAR lv_obj_t *box;
  FAR lv_obj_t *keys;
  struct tpl_busy_s parts;        /* A Busy's */
  struct tpl_choice_s choice;     /* A Choice's */
  struct tpl_number_s number;     /* A Number's */
  struct tpl_time_s time;         /* A Time's */
  struct tpl_date_s date;         /* A Date's */

  /* The answers: their ids and letters ('\0': none), their rows, the one
   * focused; no key and no tap taken before (ms), as of a question's; what
   * is asked, to know the same sheet again, some 0.5 KB of the heap (NULL:
   * no answers, or no memory for it)
   */

  uint32_t answer_ids[APP_ANSWERS];
  char answer_letters[APP_ANSWERS];
  FAR lv_obj_t *answer_rows[APP_ANSWERS];
  uint8_t nanswers;
  uint8_t answer;
  uint64_t armed;
  FAR struct app_asked_s *asked;

  /* A sheet over the whole screen has the header: the screen's title and
   * icon, given back as it closes
   */

  char title[UI_TEXT_MAX];
  char icon[8];
};

/* The header's views' menu while it is open (Cat-List-View): its frame
 * and shadow, the catcher of a tap outside it, its rows, its softkeys over
 * the screen's; the row focused; whether a field had the keys, theirs
 * again as it closes
 */

#define APP_VIEWS \
  (sizeof(((FAR pnut_ui_views_t *)0)->views) / \
   sizeof(((FAR pnut_ui_views_t *)0)->views[0]))

struct app_menu_s
{
  FAR lv_obj_t *box;              /* NULL: closed */
  FAR lv_obj_t *shadow;
  FAR lv_obj_t *catcher;
  FAR lv_obj_t *keys;
  FAR lv_obj_t *rows[APP_VIEWS];
  uint8_t focus;
  bool typing;
};

/* The open app's screen (RFC 0037): the screen on top of its own stack, as
 * its last Show described it; the template draws its content
 */

struct app_tpl_s;

struct app_scr_s
{
  uint32_t screen;                /* The app's id of it */
  FAR const struct app_tpl_s *tpl;
  char middle[sizeof(((FAR pnut_ui_show_request_t *)0)->middle)];
  bool middle_off;
  FAR const char *middle_icon;    /* Its icon's glyph, in place of it */
  uint8_t noptions;
  uint32_t option_ids[APP_OPTIONS];
  char options[APP_OPTIONS][sizeof(((FAR pnut_ui_option_t *)0)->label)];
  char letters[APP_OPTIONS];      /* '\0': none */
  FAR lv_obj_t *keys;             /* The softkeys */
  bool cancel;                    /* A Busy screen the owner may cancel */
  struct app_sheet_s sheet;
  pnut_ui_views_t views;          /* The header's, as the app gave them */
  pnut_ui_tag_t tag;              /* The header's, the same; */

  /* ... a Readout's own, drawn while that one is empty */

  char own_tag[sizeof(((FAR pnut_ui_readout_t *)0)->tag)];
  struct app_menu_s menu;

  union
    {
      struct tpl_list_s list;
      struct tpl_detail_s detail;
      struct tpl_busy_s busy;
      struct tpl_conv_s conv;
      struct tpl_form_s form;
      struct tpl_choice_s choice;
      struct tpl_editor_s editor;
      struct tpl_readout_s readout;
      struct tpl_month_s month;
      struct tpl_grid_s grid;
      struct tpl_board_s board;
    } t;
};

/* A template: whether a Show of it holds together, nothing drawn; its
 * content drawn between the header and the softkeys; its keys and taps
 * (true: taken); its share of an Update (a row; 0, or -EINVAL) and of
 * Rows (0 when taken; -EINVAL, dropped, when not the rows asked); what it
 * lets go of
 */

struct app_tpl_s
{
  CODE int (*check)(FAR const pnut_ui_show_request_t *in);
  CODE int (*build)(FAR struct screen_s *s,
                    FAR const pnut_ui_show_request_t *in);
  CODE bool (*key)(FAR struct screen_s *s, uint8_t action, uint32_t ch);
  CODE void (*event)(FAR struct screen_s *s, uint16_t id);
  CODE int (*update)(FAR struct screen_s *s,
                     FAR const pnut_ui_update_request_t *in);
  CODE int (*rows)(FAR struct screen_s *s,
                   FAR const pnut_ui_rows_request_t *in);
  CODE void (*leave)(FAR struct screen_s *s);
  FAR const char *middle;         /* The primary action's own label */
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern const struct app_tpl_s g_tpl_list;
extern const struct app_tpl_s g_tpl_detail;
extern const struct app_tpl_s g_tpl_empty;
extern const struct app_tpl_s g_tpl_busy;
extern const struct app_tpl_s g_tpl_conversation;
extern const struct app_tpl_s g_tpl_form;
extern const struct app_tpl_s g_tpl_choice;
extern const struct app_tpl_s g_tpl_editor;
extern const struct app_tpl_s g_tpl_readout;
extern const struct app_tpl_s g_tpl_month;
extern const struct app_tpl_s g_tpl_grid;
extern const struct app_tpl_s g_tpl_board;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A Readout's own tag, in the header while the app gives that none */

void app_own_tag(FAR struct screen_s *s, FAR const char *tag);

/* A minute passed, or the zone changed: a Detail's headline's time and its
 * chart drawn again where it changes them
 */

void tpl_detail_tick(FAR struct screen_s *s);

/* For the templates: an event about the screen to the app; whether the
 * primary action is on; an app's text as drawn, into out of size bytes; an
 * icon of the set by its name, or NULL
 */

void app_input(FAR struct screen_s *s, int action, uint32_t row,
               uint32_t option);
void app_page_needed(FAR struct screen_s *s, uint32_t first);
void app_newest_needed(FAR struct screen_s *s);
void app_text_event(FAR struct screen_s *s, FAR const char *text, bool live);

/* Choice's, for its screen and its sheet: whether a Show of it holds
 * together; its items as rows (h px high) in t's list, on parent, the one
 * focus names or else the one chosen focused; the item focused's id, or 0
 */

int tpl_choice_check(FAR const pnut_ui_show_request_t *in);
void tpl_choice_rows(FAR struct screen_s *s, FAR struct tpl_choice_s *t,
                     FAR lv_obj_t *parent,
                     FAR const pnut_ui_show_request_t *in, int32_t h,
                     uint16_t base);
uint32_t tpl_choice_focused(FAR struct tpl_choice_s *t);

/* Number's, for its sheet: whether a Show of it holds together; its parts
 * in the sheet's frame; a key (Delete, a digit or a letter key that types
 * one, a leading minus where the range has negatives): whether it was
 * taken; the value typed, if it is one in the range
 */

int tpl_number_check(FAR const pnut_ui_show_request_t *in);
void tpl_number_parts(FAR struct screen_s *s, FAR struct tpl_number_s *n,
                      FAR lv_obj_t *box,
                      FAR const pnut_ui_show_request_t *in);
bool tpl_number_key(FAR struct screen_s *s, FAR struct tpl_number_s *n,
                    uint8_t action, uint32_t ch);
bool tpl_number_value(FAR const struct tpl_number_s *n,
                      FAR int64_t *value);

/* Time's, for its sheet (tpl_pick.c): whether a Show of it holds
 * together; its parts on area; a key (W, S change, A, D switch, digits
 * type): whether it was taken; the time set, minutes since midnight
 */

int tpl_time_check(FAR const pnut_ui_show_request_t *in);
void tpl_time_parts(FAR struct screen_s *s, FAR struct tpl_time_s *t,
                    FAR lv_obj_t *area,
                    FAR const pnut_ui_show_request_t *in);
bool tpl_time_key(FAR struct tpl_time_s *t, uint8_t action, uint32_t ch);
uint32_t tpl_time_value(FAR const struct tpl_time_s *t);

/* Date's, for its sheet: whether a Show of it holds together; its parts
 * on area; a key, a tap on a block of id: TPL_DATE_*; whether it shows
 * the days (Cancel, else Back); the day chosen
 */

int tpl_date_check(FAR const pnut_ui_show_request_t *in);
void tpl_date_parts(FAR struct screen_s *s, FAR struct tpl_date_s *d,
                    FAR lv_obj_t *area,
                    FAR const pnut_ui_show_request_t *in);
int tpl_date_key(FAR struct screen_s *s, FAR struct tpl_date_s *d,
                 uint8_t action, uint32_t ch);
int tpl_date_tap(FAR struct screen_s *s, FAR struct tpl_date_s *d,
                 uint16_t id);
bool tpl_date_days(FAR const struct tpl_date_s *d);
void tpl_date_value(FAR const struct tpl_date_s *d, FAR pnut_ui_day_t *out);

/* A Date's day moved by months, then by days, across months and years, in
 * its range (the Month's moves); whether a day is one of the range
 */

void tpl_date_step(FAR struct tpl_date_s *d, int days, int months);
bool tpl_date_valid(FAR const pnut_ui_day_t *day);

#define TPL_DATE_TAP  0x200       /* Its blocks' ids, apart from others */

/* A Readout's: the row focused's id (0: none); whether its line holds text
 * typed since it was last submitted (the result an app carries on into it
 * is not); its line has the keys, or no longer (a sheet over it, and gone)
 */

uint32_t tpl_readout_focused(FAR struct screen_s *s);
bool tpl_readout_filled(FAR struct screen_s *s);
void tpl_readout_typing(FAR struct screen_s *s, bool typing);

/* The Board's: its own middle softkey's label, and the right one's.  Its
 * typed line given the keys again, if it has one and its cursor is hidden
 * (after a sheet, a menu); whether that holds text; cleared, from the right
 * softkey: whether there was any.  What waits dropped, as the board is no
 * longer in view; with ended, the answer owed ended too (a sheet over it).
 * The app showing the same screen again: what the old one keeps, whether it
 * keeps anything, given to the new.  Any Board that takes a Board's place
 * takes its pixels first, 54 KB that need not be there twice; given back
 * when the new screen could not be made.
 */

FAR const char *tpl_board_middle(FAR struct screen_s *s);
FAR const char *tpl_board_right(FAR struct screen_s *s);
void tpl_board_typing(FAR struct screen_s *s);
bool tpl_board_filled(FAR struct screen_s *s);
bool tpl_board_clear(FAR struct screen_s *s);
void tpl_board_drop(FAR struct screen_s *s, bool ended);
bool tpl_board_keep(FAR struct screen_s *old,
                    FAR const pnut_ui_show_request_t *in,
                    FAR struct tpl_board_keep_s *keep);
void tpl_board_back(FAR struct screen_s *old);
void tpl_board_carry(FAR struct screen_s *s,
                     FAR const pnut_ui_show_request_t *in,
                     FAR const struct tpl_board_keep_s *keep);

/* The Grid's: the move that waits dropped, and with ended the answer owed
 * ended too, as the Board's
 */

void tpl_grid_drop(FAR struct screen_s *s, bool ended);

/* The Form's text row being typed, committed, not submitted (a sheet
 * comes over it)
 */

void tpl_form_commit(FAR struct screen_s *s);

/* A Form's text row committed, or a Readout's line submitted (held: by
 * Enter or F2 held; submitted: by Enter or the primary action, not by
 * leaving the row); an event with what was set (its screen 0: the app's
 * screen's)
 */

void app_text_row(FAR struct screen_s *s, uint32_t row,
                  FAR const char *text, bool held, bool submitted);

/* A Board's line's text, its first len characters: as it is typed, or
 * submitted; the board that answers it names serial
 */

void app_text_board(FAR struct screen_s *s, FAR const char *text,
                    size_t len, bool submitted, uint32_t serial);
void app_send_input(FAR struct screen_s *s, FAR pnut_ui_input_t *in);

/* The middle softkey's label changed with the focus (a List's opens), or
 * with a Board's cursor, as a key's or a tap's handler may ask
 */

void app_middle_changed(FAR struct screen_s *s);

/* The right or the middle softkey's label changed with an app's request,
 * never from a key's or a tap's handler: the softkeys are made again at
 * once
 */

void app_right_changed(FAR struct screen_s *s);
bool app_primary_on(FAR struct screen_s *s);

/* The primary action off, or on as the app last gave it, made so by the
 * template (an Editor's Done while its text is empty): from a key, never
 * from a tap on the softkeys, which are made again
 */

void app_primary_off(FAR struct screen_s *s, bool off);

/* An app's words as shown, into out, which is returned: its text, the
 * titles it gives its screens among them, as describe_text() shows it
 */

FAR const char *app_text(FAR const char *in, FAR char *out, size_t size);

/* An app's name as shown, wherever the system says it: app its id, name
 * its manifest's, which its own catalogue translates (RFC 0008, RFC 0017)
 * as it does the reasons for its permissions; the English where it has no
 * translation; the id where there is no name, or no manifest (NULL or
 * "").  A translation is kept to what a manifest's name may hold, so that
 * what has room for the one has room for the other, and is shown as
 * describe_name() shows a network's (a word in Cyrillic drawn as Latin
 * is, its bytes).
 */

FAR const char *app_name(FAR const char *app, FAR const char *name,
                         FAR char *out, size_t size);
FAR const char *app_icon(FAR const char *name);

/* A Busy's parts made in a column (its screen's, or its sheet's), and set
 * from the app's description: the progress, 0 to 100, lights a step for
 * each tenth
 */

/* The Conversation's: the bubble focused's id (0: the composer); whether
 * typing goes to the composer (after a sheet); whether that holds text; a
 * page of older bubbles, as asked
 */

uint32_t tpl_conv_focused(FAR struct screen_s *s);
void tpl_conv_typing(FAR struct screen_s *s);
bool tpl_conv_filled(FAR struct screen_s *s);
void tpl_conv_bubbles(FAR struct screen_s *s,
                      FAR const pnut_ui_bubbles_request_t *in);

void tpl_busy_parts(FAR struct screen_s *s, FAR struct tpl_busy_s *t,
                    FAR lv_obj_t *parent, FAR const pnut_ui_busy_t *busy);
void tpl_busy_set(FAR struct screen_s *s, FAR struct tpl_busy_s *t,
                  FAR const pnut_ui_busy_t *busy);

/* The Editor's: a chunk of its text (Text): 0, or -EINVAL for one at
 * another offset or past its size; its text sent up to the app (Edited),
 * when typed into since it last was, or always: 0, or a negated errno;
 * Back, its text sent up first; whether typing goes to it (after a sheet);
 * the right softkey's label
 */

int tpl_editor_text(FAR struct screen_s *s,
                    FAR const pnut_ui_text_request_t *in);
int tpl_editor_out(FAR struct screen_s *s, FAR struct host_app_s *app,
                   int why, bool always);
void tpl_editor_back(FAR struct screen_s *s);
void tpl_editor_typing(FAR struct screen_s *s);
FAR const char *tpl_editor_right(FAR struct screen_s *s);

#endif /* __PNUT_OS_UI_APPTPL_H */
