/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_app.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NETRADIO_NETRADIO_APP_H
#define __PNUT_OS_APPS_NETRADIO_NETRADIO_APP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/audio.pnut.h"
#include "pnut/audio.topics.h"
#include "pnut/network.topics.h"
#include "pnut/ui.pnut.h"

#include "appperm.h"
#include "netradio_dir.h"
#include "netradio_name.h"
#include "netradio_store.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the services it uses: the system
 * UI, and Audio, which plays the stream (the app is its remote)
 */

#define NETRADIO_APP_ID       "org.pnut.netradio"
#define NETRADIO_APP_UI       "ui"
#define NETRADIO_APP_AUDIO    "audio"

/* Its strings, English, translated in its own domain, its id (RFC 0037);
 * without gettext (the tests), the English
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)                gettext(s)
#else
#  define _(s)                (s)
#endif

/* The header's views (Cat-List-View) */

#define NETRADIO_VIEW_POPULAR     1
#define NETRADIO_VIEW_SEARCH      2
#define NETRADIO_VIEW_FAVOURITES  3
#define NETRADIO_VIEWS            3

/* Its screens: each view's own (its List, or Busy or Empty in its place,
 * its id the view's), the search's Form, Playing, and a sheet over any
 */

#define NETRADIO_SCR_POPULAR      NETRADIO_VIEW_POPULAR
#define NETRADIO_SCR_SEARCH       NETRADIO_VIEW_SEARCH
#define NETRADIO_SCR_FAVOURITES   NETRADIO_VIEW_FAVOURITES
#define NETRADIO_SCR_FORM         4
#define NETRADIO_SCR_PLAYING      5
#define NETRADIO_SCR_SHEET        6

/* What a view's screen shows */

#define NETRADIO_SHOWN_LIST       1
#define NETRADIO_SHOWN_BUSY       2
#define NETRADIO_SHOWN_WIFI       3     /* Empty: no Wi-Fi */
#define NETRADIO_SHOWN_FAILED     4     /* Empty: the directory unreached */
#define NETRADIO_SHOWN_NONE       5     /* Empty: no stations */
#define NETRADIO_SHOWN_DENIED     6     /* Empty: not allowed the internet */

/* Options' ids */

#define NETRADIO_OPT_ADD          1     /* Add to favourites */
#define NETRADIO_OPT_REMOVE       2     /* Remove from favourites */
#define NETRADIO_OPT_REFRESH      3     /* Popular read again */
#define NETRADIO_OPT_SEARCH       4     /* New search */
#define NETRADIO_OPT_STOP         5
#define NETRADIO_OPT_NOW          6     /* Now playing: Playing shown */

/* The search's Form: its one row.  Playing: its items with an id, each
 * of which takes the focus and is replaced in place when only it changed
 * (an Update keeps the owner's focus where a Show would move it): the
 * state, the volume, a level the owner steps in place (a dash until
 * Audio tells it), the bitrate and the time played (while the stream
 * plays or connects); Enter on any of them stops and plays again
 */

#define NETRADIO_ROW_WORDS        1
#define NETRADIO_ITEM_STATE       1
#define NETRADIO_ITEM_VOLUME      2
#define NETRADIO_ITEM_BITRATE     3
#define NETRADIO_ITEM_PLAYED      4

/* The media volume's steps, as Audio's: 0 to 10 */

#define NETRADIO_VOLUME_MAX       10

/* A list's state */

#define NETRADIO_LIST_NONE        0     /* Not read */
#define NETRADIO_LIST_LOADING     1
#define NETRADIO_LIST_LOADED      2
#define NETRADIO_LIST_FAILED      3
#define NETRADIO_LIST_DENIED      4     /* Not read: no internet allowed */

/* How the stream asked for goes, as Playing says it */

#define NETRADIO_PLAY_NONE        0     /* Nothing asked */
#define NETRADIO_PLAY_CONNECTING  1
#define NETRADIO_PLAY_PLAYING     2
#define NETRADIO_PLAY_BUFFERING   3
#define NETRADIO_PLAY_STOPPED     4
#define NETRADIO_PLAY_FAILED      5

/* Why it does not play: Audio's reasons (pnut.AudioStreamReason), then
 * the app's own, for a PlayStream not taken
 */

#define NETRADIO_WHY_NO_AUDIO     100   /* Audio not reached, or silent */
#define NETRADIO_WHY_NO_STREAMS   101   /* Audio plays no streams (yet) */
#define NETRADIO_WHY_BAD_URL      102   /* Audio refused the URL */
#define NETRADIO_WHY_REFUSED      103   /* Audio refused it otherwise */
#define NETRADIO_WHY_DENIED       104   /* No internet allowed */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A list of stations: Popular's, Search's results, or the favourites */

struct netradio_list_s
{
  struct netradio_station_s st[NETRADIO_STATIONS];
  int count;
  uint8_t state;
};

/* The directory's reading, on the app's worker: its client, and what it
 * reads into, apart from the module's state; the loop copies the stations
 * into the list once it is done
 */

struct netradio_job_s
{
  struct netradio_dir_s dir;
  struct netradio_station_s out[NETRADIO_STATIONS];
  char words[NETRADIO_SEARCH_MAX + 1];
  char lookup[NETRADIO_SERVER_MAX];
  char fallback[NETRADIO_SERVER_MAX];
  unsigned int seed;
  uint8_t view;                   /* Popular's, or Search's */
  int ret;

  /* The loop's */

  FAR void *owner;
  bool ready;                     /* dir made */
  bool running;
  bool cancelled;
};

/* The app: its connections, what it knows of Audio and the network, its
 * lists, what it shows and the requests it makes (large: main() takes it
 * from the heap)
 */

struct netradio_app_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  struct pnut_audio_client_s audio;
  struct pnut_audio_info_reader_s info_reader;
  struct pnut_network_info_reader_s net_reader;
  bool ui_open;
  bool welcomed;                  /* Welcome came: its screens shown */
  bool leaving;
  bool hidden;
  bool info_open;
  bool net_open;
  uint16_t stream;
  int ret;                        /* The program's exit */

  /* The internet, asked for just before the first request (RFC 0015): the
   * directory's, or a station's stream, which Audio fetches for the app;
   * a station waiting for the owner's answer, to be asked of Audio then
   */

  struct appperm_s perm;
  bool play_owed;

  /* The audio topic's last message, and whether Wi-Fi carries traffic
   * (the network topic's link)
   */

  pnut_audio_info_t info;
  bool info_known;
  bool wifi;

  /* Where the owner is: the view, the screen on top and what a view's
   * shows, the sheet's question, each view's row focused (its id)
   */

  uint8_t view;
  uint8_t screen;
  uint8_t shown;
  uint8_t asking;
  uint32_t focus[NETRADIO_VIEWS + 1];

  /* Playing's item the owner last used (Enter, an option, a step of the
   * volume), focused when Playing is shown again; the state when that
   * item is not shown (the focus goes there); 0 for its first
   */

  uint32_t item;

  /* The lists, by view less one; the search's words, those last
   * submitted; what its Form shows, those words or the text the owner
   * left it with, not submitted; a list waiting for the worker (its view;
   * 0 for none)
   */

  struct netradio_list_s lists[NETRADIO_VIEWS];
  char words[NETRADIO_SEARCH_MAX + 1];
  char draft[NETRADIO_SEARCH_MAX + 1];
  uint8_t pending;

  /* The media volume as Playing shows it: the audio topic's, or the
   * owner's last step; SetMediaVolume in flight (one at a time), and the
   * volume it asked for: a step meanwhile is asked for once it is
   * answered
   */

  uint8_t volume;
  uint8_t volume_asked;
  bool volume_busy;

  /* What it last asked Audio to play (kept in its file): asked, its
   * PlayStream not answered yet, Stop sent, Stop owed once it is
   * answered, its handle heard of on the audio topic, the app's own reason
   * it does not play (NETRADIO_WHY_*); the URL its lists mark playing
   */

  struct netradio_last_s last;
  bool asked;
  bool waiting;
  bool stopping;
  bool stop_owed;
  bool heard;
  uint16_t why;
  char marked[NETRADIO_URL_MAX];

  /* Around the owner's answer about the internet:
   *
   *   unheard   opened on its first view, the audio topic not heard yet:
   *             the stream it first tells of is taken over, as at Welcome
   *   over      the stream that played as a station was refused, to be
   *             stopped: kept until Audio answers a Stop (0: none)
   *   before    the station that played as another was asked for, shown
   *             again if the system UI does not answer
   */

  bool unheard;
  uint32_t over;
  struct netradio_last_s before;

  FAR struct pnut_timer_s *tick;  /* Played's minute */

  /* Where its files are, the directory's names (at public addresses
   * only, unless local: the tests' server), and its clock (ms, the
   * monotonic clock): the device's, or the tests'
   */

  FAR const char *favs_path;
  FAR const char *last_path;
  FAR const char *lookup;
  FAR const char *fallback;
  bool local;
  CODE int64_t (*now)(FAR void *arg);
  FAR void *now_arg;

  struct netradio_job_s job;

  pnut_ui_show_request_t show;
  pnut_ui_show_request_t sent;    /* The last Show, unless forgotten */
  pnut_ui_update_request_t update;
  pnut_ui_rows_request_t rows;
  pnut_ui_resume_request_t resume;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop with one worker: it reads its files,
 * connects to the system UI and Audio, follows the audio and network
 * topics, and shows its screens
 */

void netradio_app_init(FAR struct netradio_app_s *d);

/* The list of a view */

FAR struct netradio_list_s *netradio_app_list(FAR struct netradio_app_s *d,
                                              uint8_t view);

/* How the stream asked for goes (NETRADIO_PLAY_*), why it does not play
 * (Audio's reason or the app's, 0 for none) and the HTTP status with
 * Audio's reason HTTP; whether it is one that plays or will
 */

int netradio_app_state(FAR struct netradio_app_s *d, FAR uint16_t *why,
                       FAR uint32_t *http);
bool netradio_app_active(FAR struct netradio_app_s *d);

/* The screen on top, built into d->show from the state, as the app sends
 * it (so that the screens' tests draw it): a view's (d->shown says what
 * it shows), the search's Form, Playing; the sheet saying the favourites
 * are full; a row of a view's list, by its index
 */

void netradio_app_build(FAR struct netradio_app_s *d);
void netradio_app_build_full(FAR struct netradio_app_s *d);
void netradio_app_row(FAR struct netradio_app_s *d, uint8_t view, int i,
                      FAR pnut_ui_row_t *row);

/* The header's views (a Show's, or an Update's when only the favourites'
 * count changed)
 */

void netradio_app_views(FAR struct netradio_app_s *d,
                        FAR pnut_ui_views_t *v);

/* A view's screen, Playing or the Form shown (netradio_app.c): its list
 * read first when it is due; Playing's minute timer armed or stopped
 */

void netradio_app_go(FAR struct netradio_app_s *d, uint8_t screen);

#endif /* __PNUT_OS_APPS_NETRADIO_NETRADIO_APP_H */
