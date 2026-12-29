/****************************************************************************
 * pnut-os/tests/unit/test_ui_radio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's screens as the system UI draws them: built by the app's
 * own code (netradio_app_build) from a made-up state, sent by a fake app,
 * drawn, and kept as tests/screens/radio-*.  Every station is made up;
 * their names in Cyrillic and Arabic too, and what the app sends of them
 * is what the system UI draws as it is (describe_name changes nothing).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "describe.h"
#include "keymap.h"
#include "perm.h"

#include "netradio_app.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RADIO       "org.pnut.netradio"
#define KIWI_URL    "http://kiwi.example:8000/jazz"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM
};

/* The app's state its screens are built from, made up for each test */

static FAR struct netradio_app_s *g_d;
static int64_t g_t;
static int g_from;                /* The app's events before a key */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t clock_now(FAR void *arg)
{
  return g_t;
}

static void station(FAR struct netradio_station_s *st, FAR const char *name,
                    FAR const char *tags, FAR const char *country,
                    unsigned int kbps, FAR const char *url)
{
  memset(st, 0, sizeof(*st));
  strlcpy(st->name, name, sizeof(st->name));
  strlcpy(st->tags, tags, sizeof(st->tags));
  strlcpy(st->country, country, sizeof(st->country));
  strlcpy(st->url, url, sizeof(st->url));
  st->bitrate = kbps;
}

/* Popular, made up: Latin, Latin-1, Cyrillic (Radio Kedr, Zhuravl FM in
 * capitals), Arabic alone (Idhaat al-Nakhil), Arabic with Latin (Radio
 * al-Nakhil - Palm Radio), a bitrate not known, no tags
 */

static void fill_popular(void)
{
  FAR struct netradio_list_s *l = &g_d->lists[0];

  station(&l->st[0], "Kiwi Jazz Lounge", "jazz,lounge,smooth", "ZZ", 128,
          KIWI_URL);
  station(&l->st[1], "Caf\xc3\xa9 \xc5\x81\xc3\xb3" "d\xc5\xba FM",
          "chanson,pop", "YY", 96, "http://cafe.example/live");
  station(&l->st[2], "\xd0\xa0\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xbe "
          "\xd0\x9a\xd0\xb5\xd0\xb4\xd1\x80",
          "\xd0\xbd\xd0\xbe\xd0\xb2\xd0\xbe\xd1\x81\xd1\x82\xd0\xb8,pop",
          "XQ", 128, "http://kedr.example/mp3");
  station(&l->st[3], "\xd8\xa5\xd8\xb0\xd8\xa7\xd8\xb9\xd8\xa9 "
          "\xd8\xa7\xd9\x84\xd9\x86\xd8\xae\xd9\x8a\xd9\x84", "news,talk",
          "XP", 64, "http://palm.example/live");
  station(&l->st[4], "\xd8\xb1\xd8\xa7\xd8\xaf\xd9\x8a\xd9\x88 "
          "\xd8\xa7\xd9\x84\xd9\x86\xd8\xae\xd9\x8a\xd9\x84 - Palm Radio",
          "arabic,music", "XP", 128, "http://palmradio.example/");
  station(&l->st[5], "Fjord Talk", "talk,news,culture,science", "YY", 0,
          "http://fjord.example/talk");
  station(&l->st[6], "\xd0\x96\xd0\xa3\xd0\xa0\xd0\x90\xd0\x92\xd0\x9b\xd0"
          "\xac FM", "", "XQ", 112, "http://zhuravl.example/");
  station(&l->st[7], "No Tags Radio", "", "", 32, "http://notags.example/");
  l->count = 8;
  l->state = NETRADIO_LIST_LOADED;
}

/* Popular, n stations: "Station 00" on */

static void fill_many(int n)
{
  FAR struct netradio_list_s *l = &g_d->lists[0];
  char name[16];
  char url[32];
  int i;

  for (i = 0; i < n; i++)
    {
      snprintf(name, sizeof(name), "Station %02d", i);
      snprintf(url, sizeof(url), "http://s%d.example/", i);
      station(&l->st[i], name, "pop", "ZZ", 64 + i, url);
    }

  l->count = n;
  l->state = NETRADIO_LIST_LOADED;
}

static void fill_favourites(void)
{
  FAR struct netradio_list_s *l = &g_d->lists[2];

  station(&l->st[0], "Kiwi Jazz Lounge", "jazz,lounge,smooth", "ZZ", 128,
          KIWI_URL);
  station(&l->st[1], "\xd0\xa0\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xbe "
          "\xd0\x9a\xd0\xb5\xd0\xb4\xd1\x80", "pop", "XQ", 128,
          "http://kedr.example/mp3");
  station(&l->st[2], "Fjord Talk", "talk", "YY", 0,
          "http://fjord.example/talk");
  l->count = 3;
  l->state = NETRADIO_LIST_LOADED;
}

/* Kiwi Jazz Lounge asked of Audio, 12 minutes ago, as stream 7 */

static void asked_kiwi(void)
{
  station(&g_d->last.station, "Kiwi Jazz Lounge", "jazz,lounge,smooth",
          "ZZ", 128, KIWI_URL);
  g_d->last.handle = 7;
  g_d->last.asked  = g_t - 12 * 60000 - 5000;
  g_d->asked = true;
  g_d->heard = true;
}

static void topic(int state, int reason, uint32_t http, uint32_t kbps)
{
  memset(&g_d->info, 0, sizeof(g_d->info));
  g_d->info.stream        = 7;
  g_d->info.stream_state  = state;
  g_d->info.stream_reason = reason;
  g_d->info.stream_http   = http;
  g_d->info.stream_kbps   = kbps;
  g_d->info.volume_media  = 6;
  g_d->info_known = true;
  g_d->volume = 6;
}

/* Everything the app sends the system UI draws as it is */

static void check_drawn(FAR const pnut_ui_show_request_t *in)
{
  char out[UI_TEXT_MAX];
  int i;

  describe_name(in->title, out, sizeof(out));
  assert_string_equal(out, in->title);
  if (in->which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG)
    {
      for (i = 0; i < in->content.list.rows_count; i++)
        {
          describe_name(in->content.list.rows[i].title, out, sizeof(out));
          assert_string_equal(out, in->content.list.rows[i].title);
          describe_name(in->content.list.rows[i].detail, out, sizeof(out));
          assert_string_equal(out, in->content.list.rows[i].detail);
        }
    }

  if (in->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG)
    {
      for (i = 0; i < in->content.detail.items_count; i++)
        {
          if (in->content.detail.items[i].which_value !=
              PNUT_UI_ITEM_TEXT_TAG)
            {
              continue;           /* A level: no text */
            }

          describe_name(in->content.detail.items[i].value.text, out,
                        sizeof(out));
          assert_string_equal(out, in->content.detail.items[i].value.text);
        }
    }
}

static void send_show(void)
{
  netradio_app_build(g_d);
  check_drawn(&g_d->show);
  app_send_show(&g_app, &g_d->show);
}

static void connect_app(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void views_menu(void)
{
  tap(60, 3 + 13 + 13);           /* The title */
}

/* The screens' states */

static void popular(void)
{
  fill_popular();
  asked_kiwi();
  topic(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0, 128);
  g_d->view   = NETRADIO_VIEW_POPULAR;
  g_d->screen = NETRADIO_SCR_POPULAR;
  send_show();
  assert_string_equal(g_d->show.content.list.rows[2].title, "Radio Kedr");
  assert_string_equal(g_d->show.content.list.rows[3].title,
                      "XP \xc2\xb7 news, talk");
  assert_string_equal(g_d->show.content.list.rows[4].title, "Palm Radio");
}

static void busy(void)
{
  g_d->lists[0].state = NETRADIO_LIST_LOADING;
  g_d->screen = NETRADIO_SCR_POPULAR;
  send_show();
}

static void unreachable(void)
{
  g_d->lists[0].state = NETRADIO_LIST_FAILED;
  g_d->screen = NETRADIO_SCR_POPULAR;
  send_show();
}

/* The app's own manifest, as on the device, in place of the test's */

static void own_manifest(void)
{
  char cmd[256];

  snprintf(cmd, sizeof(cmd), "cp %s/%s.manifest %s/", APPS_DIR, RADIO,
           g_apps);
  assert_int_equal(system(cmd), 0);
}

static void asked(FAR struct pnut_ui_client_s *client, int status,
                  FAR const pnut_ui_ask_reply_t *out,
                  FAR const pnut_error_t *err, FAR void *arg)
{
  assert_int_equal(status, PNUT_STATUS_OK);
  assert_int_equal(out->answer, PERM_ASK);
  assert_true(out->coming);
}

static void ask_internet(void)
{
  pnut_ui_ask_request_t in;

  memset(&in, 0, sizeof(in));
  in.kind = PERM_INTERNET;
  assert_int_equal(pnut_ui_ask(&g_app.client, &in, 3000, asked, NULL), 0);
}

static void sheet_allow(void)
{
  assert_true(ui_options_open(&g_ui));
  key('y', false);
}

static void sheet_allowed(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_PERMISSION_TAG), 1);
  assert_int_equal(perm_answer(&g_ui.perm, RADIO, PERM_INTERNET),
                   PERM_ALLOWED);
}

static void no_internet(void)
{
  g_d->lists[0].state = NETRADIO_LIST_DENIED;
  g_d->screen = NETRADIO_SCR_POPULAR;
  send_show();
}

static void no_wifi(void)
{
  g_d->wifi   = false;
  g_d->screen = NETRADIO_SCR_POPULAR;
  send_show();
}

static void search_form(void)
{
  strcpy(g_d->words, "jazz");
  strcpy(g_d->draft, "jazz");     /* The Form's: the words searched */
  g_d->view   = NETRADIO_VIEW_SEARCH;
  g_d->screen = NETRADIO_SCR_FORM;
  send_show();
}

static void search_results(void)
{
  FAR struct netradio_list_s *l = &g_d->lists[1];

  station(&l->st[0], "Kiwi Jazz Lounge", "jazz,lounge,smooth", "ZZ", 128,
          KIWI_URL);
  station(&l->st[1], "Late Jazz Nights", "jazz,blues", "YY", 64,
          "http://late.example/jazz");
  l->count = 2;
  l->state = NETRADIO_LIST_LOADED;
  strcpy(g_d->words, "jazz");
  g_d->view   = NETRADIO_VIEW_SEARCH;
  g_d->screen = NETRADIO_SCR_SEARCH;
  send_show();
}

static void search_none(void)
{
  g_d->lists[1].count = 0;
  g_d->lists[1].state = NETRADIO_LIST_LOADED;
  strcpy(g_d->words, "zzyzx");
  g_d->view   = NETRADIO_VIEW_SEARCH;
  g_d->screen = NETRADIO_SCR_SEARCH;
  send_show();
}

static void favourites_empty(void)
{
  g_d->lists[2].count = 0;
  g_d->lists[2].state = NETRADIO_LIST_LOADED;
  g_d->view   = NETRADIO_VIEW_FAVOURITES;
  g_d->screen = NETRADIO_SCR_FAVOURITES;
  send_show();
}

static void favourites(void)
{
  fill_favourites();
  g_d->view   = NETRADIO_VIEW_FAVOURITES;
  g_d->screen = NETRADIO_SCR_FAVOURITES;
  send_show();
}

static void favourites_full(void)
{
  netradio_app_build_full(g_d);
  app_send_show(&g_app, &g_d->show);
}

static void playing_in(int state, int reason, uint32_t http)
{
  asked_kiwi();
  topic(state, reason, http, 128);
  g_d->screen = NETRADIO_SCR_PLAYING;
  send_show();
}

static void play_connecting(void)
{
  asked_kiwi();
  g_d->waiting = true;
  g_d->screen  = NETRADIO_SCR_PLAYING;
  send_show();
  g_d->waiting = false;
}

static void play_playing(void)
{
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0);
}

static void play_buffering(void)
{
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING, 0, 0);
}

static void play_stopped(void)
{
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_NONE, 0, 0);
}

static void play_failed(void)
{
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED,
             PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP, 404);
}

static void play_https(void)
{
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED,
             PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTPS, 0);
}

static void play_no_internet(void)
{
  g_d->why = NETRADIO_WHY_DENIED;
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_NONE, 0, 0);
  g_d->why = 0;
}

static void play_no_wifi(void)
{
  g_d->wifi = false;
  playing_in(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_NONE, 0, 0);
}

/* Thirty stations, the twenty-fifth playing on top; Back to the list,
 * its focus as the app keeps it, on that row
 */

static void far_playing(void)
{
  fill_many(30);
  station(&g_d->last.station, "Station 24", "pop", "ZZ", 88,
          "http://s24.example/");
  g_d->last.handle = 7;
  g_d->last.asked  = g_t - 5000;
  g_d->asked = true;
  g_d->heard = true;
  topic(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0, 88);
  g_d->view   = NETRADIO_VIEW_POPULAR;
  g_d->screen = NETRADIO_SCR_PLAYING;
  send_show();
}

static void far_list(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  g_d->focus[NETRADIO_VIEW_POPULAR] = 25;
  g_d->screen = NETRADIO_SCR_POPULAR;
  send_show();
}

static void far_taken(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
  g_from = g_app.nevents;
  key(KEYMAP_ENTER, true);
}

static void far_entered(void)
{
  FAR const pnut_ui_input_t *in;

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 1);
  assert_int_equal(in->screen, NETRADIO_SCR_POPULAR);
  assert_int_equal(in->row, 1);
}

/* A station added from the list: the views' count updated alone */

static void far_count(void)
{
  pnut_ui_update_request_t up;

  g_d->lists[2].st[0] = g_d->lists[0].st[24];
  g_d->lists[2].count = 1;
  memset(&up, 0, sizeof(up));
  up.screen = NETRADIO_SCR_POPULAR;
  up.which_change = PNUT_UI_UPDATE_REQUEST_VIEWS_TAG;
  netradio_app_views(g_d, &up.change.views);
  app_send_update(&g_app, &up);
}

static void far_counted(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
}

/* Playing's volume: S to it (under Now), D a step up; the app's Update
 * of Played a minute on, the focus kept on the volume, which D steps on;
 * Enter there, the screen's action
 */

static void volume_focus(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  g_from = g_app.nevents;
  key('s', false);
  key('d', false);
}

static void volume_stepped(void)
{
  FAR const pnut_ui_input_t *in;
  pnut_ui_update_request_t up;
  int i;

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VALUE_CHANGED, &in), 1);
  assert_int_equal(in->screen, NETRADIO_SCR_PLAYING);
  assert_int_equal(in->row, NETRADIO_ITEM_VOLUME);
  assert_int_equal(in->which_value, PNUT_UI_INPUT_NUMBER_TAG);
  assert_int_equal(in->value.number, 7);

  g_t += 60000;
  netradio_app_build(g_d);
  memset(&up, 0, sizeof(up));
  up.screen = NETRADIO_SCR_PLAYING;
  up.which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
  for (i = 0; i < g_d->show.content.detail.items_count; i++)
    {
      if (g_d->show.content.detail.items[i].id == NETRADIO_ITEM_PLAYED)
        {
          up.change.item = g_d->show.content.detail.items[i];
        }
    }

  assert_string_equal(up.change.item.value.text, "13 min");
  app_send_update(&g_app, &up);
}

static void volume_updated(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
  assert_int_equal(ui_top(&g_ui)->focus, 2);
  g_from = g_app.nevents;
  key('d', false);
}

static void volume_enter(void)
{
  FAR const pnut_ui_input_t *in;

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VALUE_CHANGED, &in), 1);
  assert_int_equal(in->row, NETRADIO_ITEM_VOLUME);
  assert_int_equal(in->value.number, 8);
  g_from = g_app.nevents;
  key(KEYMAP_ENTER, true);
}

static void volume_entered(void)
{
  FAR const pnut_ui_input_t *in;

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 1);
  assert_int_equal(in->screen, NETRADIO_SCR_PLAYING);
  assert_int_equal(in->row, NETRADIO_ITEM_VOLUME);
}

/* Playing's volume not heard yet: Connecting's dash in its place, S to
 * it; the app's Updates once Audio's topic came, one by one (the level,
 * Now, the bitrate, the time played: the items Connecting showed, each
 * in its place), taken, the focus kept on the volume, which D steps
 */

static void heard_focus(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_d->show.content.detail.items[1].id,
                   NETRADIO_ITEM_VOLUME);
  assert_int_equal(g_d->show.content.detail.items[1].which_value,
                   PNUT_UI_ITEM_TEXT_TAG);
  key('s', false);
}

static void heard_item(uint32_t id)
{
  pnut_ui_update_request_t up;
  int i;

  memset(&up, 0, sizeof(up));
  up.screen = NETRADIO_SCR_PLAYING;
  up.which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
  for (i = 0; i < g_d->show.content.detail.items_count; i++)
    {
      if (g_d->show.content.detail.items[i].id == id)
        {
          up.change.item = g_d->show.content.detail.items[i];
        }
    }

  assert_int_equal(up.change.item.id, id);
  app_send_update(&g_app, &up);
}

static void heard_level(void)
{
  assert_int_equal(ui_top(&g_ui)->focus, 2);
  topic(PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0, 128);
  netradio_app_build(g_d);
  assert_int_equal(g_d->show.content.detail.items_count, 5);
  heard_item(NETRADIO_ITEM_VOLUME);
}

static void heard_now(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
  heard_item(NETRADIO_ITEM_STATE);
}

static void heard_bitrate(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
  heard_item(NETRADIO_ITEM_BITRATE);
}

static void heard_played(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
  heard_item(NETRADIO_ITEM_PLAYED);
}

static void heard_step(void)
{
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_app.code, 0);
  assert_int_equal(ui_top(&g_ui)->focus, 2);
  g_from = g_app.nevents;
  key('d', false);
}

static void heard_stepped(void)
{
  FAR const pnut_ui_input_t *in;

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VALUE_CHANGED, &in), 1);
  assert_int_equal(in->screen, NETRADIO_SCR_PLAYING);
  assert_int_equal(in->row, NETRADIO_ITEM_VOLUME);
  assert_int_equal(in->value.number, 7);
}

/* Each screen kept, as radio-<name> */

#define IMG(name, file) \
  static void img_##name(void) \
  { \
    save(file); \
  }

IMG(popular, "radio-popular")
IMG(popular_options, "radio-popular-options")
IMG(views, "radio-views")
IMG(busy, "radio-busy")
IMG(unreachable, "radio-unreachable")
IMG(no_wifi, "radio-no-wifi")
IMG(sheet, "radio-permission")
IMG(no_internet, "radio-no-internet")
IMG(play_no_internet, "radio-playing-no-internet")
IMG(search, "radio-search")
IMG(results, "radio-search-results")
IMG(none, "radio-search-none")
IMG(fav_empty, "radio-favourites-empty")
IMG(favs, "radio-favourites")
IMG(fav_full, "radio-favourites-full")
IMG(connecting, "radio-playing-connecting")
IMG(playing, "radio-playing")
IMG(playing_options, "radio-playing-options")
IMG(buffering, "radio-playing-buffering")
IMG(stopped, "radio-playing-stopped")
IMG(failed, "radio-playing-failed")
IMG(https, "radio-playing-https")
IMG(play_no_wifi, "radio-playing-no-wifi")
IMG(volume, "radio-playing-volume")

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, RADIO);
  g_manifest_name = "Radio";
  write_manifest(RADIO, "netradio",
                 sizeof(g_templates) / sizeof(g_templates[0]),
                 g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  netradio_app_init(g_d);
  g_d->now  = clock_now;
  g_d->wifi = true;
  g_d->lists[2].state = NETRADIO_LIST_LOADED;
  g_t = 50000000;
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_radio_lists
 *
 * Description:
 *   Popular: names the fonts draw (Cyrillic spelled, Arabic alone told by
 *   country and tags, Arabic with Latin its Latin), "tags · kbps", the
 *   station playing marked; its Options; the header's views; Busy while
 *   the directory answers; the directory unreached; no Wi-Fi.
 ****************************************************************************/

static void test_radio_lists(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, popular },
    { 900, img_popular },
    { 950, options },
    { 1900, img_popular_options },
    { 1950, options },
    { 2000, views_menu },
    { 2900, img_views },
    { 2950, views_menu },
    { 3000, busy },
    { 3900, img_busy },
    { 4000, unreachable },
    { 4900, img_unreachable },
    { 5000, no_wifi },
    { 5900, img_no_wifi },
    { 5950, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_internet
 *
 * Description:
 *   The internet's sheet from the app's own manifest, over Popular's Busy
 *   as the app first opens: what it is for, any site, not encrypted.  Y
 *   allows, and the app is told.  Without it: the Empty that says so, and
 *   Playing's Why.
 ****************************************************************************/

static void test_radio_internet(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, busy },
    { 300, ask_internet },
    { 900, img_sheet },
    { 3000, sheet_allow },
    { 3200, sheet_allowed },
    { 3300, no_internet },
    { 4200, img_no_internet },
    { 4300, play_no_internet },
    { 5200, img_play_no_internet },
    { 5250, NULL },
  };

  own_manifest();
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_search
 *
 * Description:
 *   Search's Form, one field; its results, the Search view; none found.
 ****************************************************************************/

static void test_radio_search(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, search_form },
    { 900, img_search },
    { 1000, search_results },
    { 1900, img_results },
    { 2000, search_none },
    { 2900, img_none },
    { 2950, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_favourites
 *
 * Description:
 *   No favourites yet; three; full, the sheet that says so.
 ****************************************************************************/

static void test_radio_favourites(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, favourites_empty },
    { 900, img_fav_empty },
    { 1000, favourites },
    { 1900, img_favs },
    { 2000, favourites_full },
    { 2900, img_fav_full },
    { 2950, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_playing
 *
 * Description:
 *   Playing in each state: Connecting... (the volume, the bitrate and
 *   the time played a dash each: Audio's topic not heard yet), Playing
 *   (the volume, 6 of 10, bitrate as decoded, time played), its Options,
 *   Buffering..., Stopped, Can't play this station (the station answered
 *   404; https), Stopped without Wi-Fi: no bitrate nor time played.
 ****************************************************************************/

static void test_radio_playing(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, play_connecting },
    { 900, img_connecting },
    { 1000, play_playing },
    { 1900, img_playing },
    { 1950, options },
    { 2900, img_playing_options },
    { 2950, options },
    { 3000, play_buffering },
    { 3900, img_buffering },
    { 4000, play_stopped },
    { 4900, img_stopped },
    { 5000, play_failed },
    { 5900, img_failed },
    { 6000, play_https },
    { 6900, img_https },
    { 7000, play_no_wifi },
    { 7900, img_play_no_wifi },
    { 7950, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_far_focus
 *
 * Description:
 *   Thirty stations, the twenty-fifth opened, Playing on top, then the
 *   list again (Back): the system UI takes it (its focus on a row the
 *   Show carries), and Enter reaches the app from the list, not from
 *   Playing; a favourite added, the views' count updated alone, taken.
 ****************************************************************************/

static void test_radio_far_focus(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, far_playing },
    { 500, far_list },
    { 900, far_taken },
    { 1200, far_entered },
    { 1300, far_count },
    { 1600, far_counted },
    { 1650, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_volume
 *
 * Description:
 *   Playing's Volume as the system UI takes it: S focuses it, under Now;
 *   D steps it up, sent to the app as its item's VALUE_CHANGED (7); the
 *   app's Update of Played (a minute on) taken, the focus kept on the
 *   Volume and its level as stepped, so that D steps it on (8); Enter
 *   there reaches the app as the Volume's ROW_OPENED, which stops it.
 ****************************************************************************/

static void test_radio_volume(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, play_playing },
    { 1100, volume_focus },
    { 1400, volume_stepped },
    { 1700, volume_updated },
    { 2600, img_volume },
    { 2700, volume_enter },
    { 3000, volume_entered },
    { 3050, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_radio_volume_heard
 *
 * Description:
 *   Playing's items the same from Connecting on: the volume, a dash until
 *   Audio's topic is heard, focused (S); the app's Updates as the topic
 *   comes, the dash become a level among them, taken, the focus kept on
 *   it, so that D steps it (7), sent as its VALUE_CHANGED.
 ****************************************************************************/

static void test_radio_volume_heard(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, play_connecting },
    { 1000, heard_focus },
    { 1300, heard_level },
    { 1600, heard_now },
    { 1900, heard_bitrate },
    { 2200, heard_played },
    { 2500, heard_step },
    { 2800, heard_stepped },
    { 2850, NULL },
  };

  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_radio_lists, setup, teardown),
    cmocka_unit_test_setup_teardown(test_radio_internet, setup, teardown),
    cmocka_unit_test_setup_teardown(test_radio_search, setup, teardown),
    cmocka_unit_test_setup_teardown(test_radio_favourites, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_radio_playing, setup, teardown),
    cmocka_unit_test_setup_teardown(test_radio_far_focus, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_radio_volume, setup, teardown),
    cmocka_unit_test_setup_teardown(test_radio_volume_heard, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_radio", tests, NULL, NULL);
}
