/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_show.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's screens, built from its state (netradio_app.h): each
 * view's List of stations, or Busy while the directory answers, or an
 * Empty in its place (no Wi-Fi, the directory unreached, no stations, no
 * favourites), the header's views over them all; the search's Form;
 * Playing, a Detail (the nearest template: the note's To draw) of what
 * the app last asked Audio to play, how it goes as the audio topic says,
 * the media volume (a level the owner steps in place), its bitrate as
 * decoded and the time played; the sheet that says the favourites are
 * full.  Every station's word goes through netradio_name.c, so that the
 * system UI draws it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "netradio_app.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SHOW_DOT        " \xc2\xb7 "
#define SHOW_ROWS       20        /* A Show's rows, then pages */

/* A value not known yet: a dash */

#define SHOW_NONE       "\xe2\x80\x94"

/* A row's tags, in bytes with their NUL, so that its second line fits the
 * screen's width (the system UI cuts it, the bitrate first): beside the
 * bitrate, beside it on the row marked playing, alone
 */

#define SHOW_TAGS_RATE    27
#define SHOW_TAGS_MARKED  17
#define SHOW_TAGS_ALONE   35

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const char *show_view_name(uint8_t view)
{
  switch (view)
    {
      case NETRADIO_VIEW_SEARCH:
        return _("Search");

      case NETRADIO_VIEW_FAVOURITES:
        return _("Favourites");

      default:
        return _("Popular");
    }
}

/* The header's views: Popular, Search, Favourites with their count */

static void show_views(FAR struct netradio_app_s *d,
                       FAR pnut_ui_show_request_t *in)
{
  in->has_views = true;
  netradio_app_views(d, &in->views);
}

static void show_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                        FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

/* A bitrate, "128 kbps" */

static void show_kbps(uint32_t kbps, FAR char *buf, size_t size)
{
  snprintf(buf, size, _("%u kbps"), (unsigned int)kbps);
}

/* The time played, by the minute */

static void show_minutes(int64_t ms, FAR char *buf, size_t size)
{
  uint64_t m = ms > 0 ? (uint64_t)ms / 60000 : 0;

  if (m < 60)
    {
      snprintf(buf, size, _("%u min"), (unsigned int)m);
    }
  else
    {
      snprintf(buf, size, _("%lu h %u min"), (unsigned long)(m / 60),
               (unsigned int)(m % 60));
    }
}

/* The stream's state in a word or two */

static FAR const char *show_state(int state)
{
  switch (state)
    {
      case NETRADIO_PLAY_CONNECTING:
        return _("Connecting\xe2\x80\xa6");

      case NETRADIO_PLAY_PLAYING:
        return _("Playing");

      case NETRADIO_PLAY_BUFFERING:
        return _("Buffering\xe2\x80\xa6");

      case NETRADIO_PLAY_FAILED:
        return _("Can\xe2\x80\x99t play this station");

      default:
        return _("Stopped");
    }
}

/* Why it does not play, in plain words */

static void show_why(uint16_t why, uint32_t http, FAR char *buf,
                     size_t size)
{
  FAR const char *text = "";

  switch (why)
    {
      case PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_NETWORK:
        text = _("The station didn\xe2\x80\x99t answer");
        break;

      case PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP:
        snprintf(buf, size, _("The station answered %u"),
                 (unsigned int)http);
        return;

      case PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NOT_MP3:
        text = _("It doesn\xe2\x80\x99t send MP3");
        break;

      case PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTPS:
        text = _("It needs https: not yet");
        break;

      case PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_ENDED:
        text = _("The station ended the stream");
        break;

      case PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_SPEAKER:
        text = _("The speaker isn\xe2\x80\x99t working");
        break;

      case NETRADIO_WHY_NO_AUDIO:
        text = _("Audio isn\xe2\x80\x99t answering");
        break;

      case NETRADIO_WHY_NO_STREAMS:
        text = _("Audio can\xe2\x80\x99t play streams yet");
        break;

      case NETRADIO_WHY_BAD_URL:
        text = _("Audio can\xe2\x80\x99t play its address");
        break;

      case NETRADIO_WHY_REFUSED:
        text = _("Audio refused it");
        break;

      case NETRADIO_WHY_DENIED:
        text = _("Radio can\xe2\x80\x99t use the internet");
        break;

      default:
        break;
    }

  strlcpy(buf, text, size);
}

static FAR pnut_ui_item_t *show_item(FAR pnut_ui_detail_t *dt,
                                     FAR const char *label,
                                     FAR const char *text)
{
  FAR pnut_ui_item_t *it = &dt->items[dt->items_count++];

  strlcpy(it->label, label, sizeof(it->label));
  it->which_value = PNUT_UI_ITEM_TEXT_TAG;
  netradio_name_cut(text, it->value.text, sizeof(it->value.text));
  return it;
}

/* Now playing, on a view's screen once a station was asked for: Playing
 * shown again (Options carry it whether it plays or not, so that a list
 * is not shown again, its focus lost, as the stream comes and goes)
 */

static void show_now(FAR struct netradio_app_s *d,
                     FAR pnut_ui_show_request_t *in)
{
  if (d->asked)
    {
      show_option(in, NETRADIO_OPT_NOW, _("Now playing"), "p");
    }
}

static void show_empty(FAR pnut_ui_show_request_t *in,
                       FAR const char *heading, FAR const char *text,
                       FAR const char *icon, FAR const char *middle)
{
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(in->content.empty.heading, heading,
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text, text, sizeof(in->content.empty.text));
  strlcpy(in->content.empty.icon, icon, sizeof(in->content.empty.icon));
  if (middle != NULL)
    {
      strlcpy(in->middle, middle, sizeof(in->middle));
    }
  else
    {
      in->middle_off = true;
    }
}

/* A view's screen: its List, Busy while it is read, or an Empty */

static void show_view(FAR struct netradio_app_s *d,
                      FAR pnut_ui_show_request_t *in)
{
  uint8_t view = d->screen;
  FAR struct netradio_list_s *l = netradio_app_list(d, view);
  int i;

  strlcpy(in->title, show_view_name(view), sizeof(in->title));
  show_views(d, in);

  if (!d->wifi)
    {
      d->shown = NETRADIO_SHOWN_WIFI;
      show_empty(in, _("Connect to Wi-Fi to play radio"),
                 _("Radio plays over Wi-Fi only, never over mobile "
                   "data."), "wifi", NULL);
      show_now(d, in);
      return;
    }

  if (view != NETRADIO_VIEW_FAVOURITES &&
      (l->state == NETRADIO_LIST_LOADING || l->state == NETRADIO_LIST_NONE))
    {
      d->shown = NETRADIO_SHOWN_BUSY;
      in->which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
      strlcpy(in->content.busy.heading,
              view == NETRADIO_VIEW_SEARCH ?
              _("Searching\xe2\x80\xa6") :
              _("Finding stations\xe2\x80\xa6"),
              sizeof(in->content.busy.heading));
      strlcpy(in->content.busy.text, _("Asking radio-browser.info"),
              sizeof(in->content.busy.text));
      in->content.busy.cancel = true;
      return;
    }

  if (l->state == NETRADIO_LIST_DENIED)
    {
      d->shown = NETRADIO_SHOWN_DENIED;
      show_empty(in, _("Radio can\xe2\x80\x99t use the internet"),
                 _("Allow it in Settings: Notifications, then Radio."),
                 "netradio", NULL);
      show_now(d, in);
      return;
    }

  if (l->state == NETRADIO_LIST_FAILED)
    {
      d->shown = NETRADIO_SHOWN_FAILED;
      show_empty(in, _("Can\xe2\x80\x99t reach the station directory"),
                 _("radio-browser.info didn\xe2\x80\x99t answer. Check the "
                   "connection, then try again."), "netradio",
                 _("Try again"));
      show_now(d, in);
      return;
    }

  if (l->count == 0)
    {
      d->shown = NETRADIO_SHOWN_NONE;
      if (view == NETRADIO_VIEW_FAVOURITES)
        {
          show_empty(in, _("No favourites yet"),
                     _("On a station\xe2\x80\x99s screen: Options, then "
                       "Add to favourites."), "pin", _("Popular"));
        }
      else if (view == NETRADIO_VIEW_SEARCH)
        {
          show_empty(in, _("No stations found"),
                     _("Only stations that send MP3 without https are "
                       "found. Try other words."), "netradio",
                     _("New search"));
        }
      else
        {
          show_empty(in, _("No stations"),
                     _("The directory listed none just now."), "netradio",
                     _("Try again"));
        }

      show_now(d, in);
      return;
    }

  d->shown = NETRADIO_SHOWN_LIST;
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  strlcpy(in->middle, _("Play"), sizeof(in->middle));
  if (view == NETRADIO_VIEW_FAVOURITES)
    {
      show_option(in, NETRADIO_OPT_REMOVE, _("Remove from favourites"),
                  "r");
    }
  else
    {
      show_option(in, NETRADIO_OPT_ADD, _("Add to favourites"), "f");
      if (view == NETRADIO_VIEW_SEARCH)
        {
          show_option(in, NETRADIO_OPT_SEARCH, _("New search"), "n");
        }
      else
        {
          show_option(in, NETRADIO_OPT_REFRESH, _("Refresh"), "r");
        }
    }

  show_now(d, in);
  in->content.list.count = l->count;
  for (i = 0; i < l->count && i < SHOW_ROWS; i++)
    {
      netradio_app_row(d, view, i, &in->content.list.rows[i]);
    }

  in->content.list.rows_count = i;

  /* The row focused, if the Show carries it (the system UI refuses a
   * focus on a row it does not hold); past them, the first: the place is
   * lost (a Show carries the first rows only)
   */

  in->focus = d->focus[view] <= (uint32_t)i ? d->focus[view] : 0;
  d->focus[view] = in->focus;
  strlcpy(d->marked, netradio_app_active(d) ? d->last.station.url : "",
          sizeof(d->marked));
}

/* The search's Form: the words searched, or those the owner typed and
 * left it with
 */

static void show_form(FAR struct netradio_app_s *d,
                      FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_form_row_t *r = &in->content.form.rows[0];

  strlcpy(in->title, _("Search"), sizeof(in->title));
  show_views(d, in);
  if (!d->wifi)
    {
      d->shown = NETRADIO_SHOWN_WIFI;
      show_empty(in, _("Connect to Wi-Fi to play radio"),
                 _("Radio plays over Wi-Fi only, never over mobile "
                   "data."), "wifi", NULL);
      return;
    }

  d->shown = 0;
  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in->focus = NETRADIO_ROW_WORDS;
  in->content.form.rows_count = 1;
  r->id = NETRADIO_ROW_WORDS;
  r->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
  strlcpy(r->label, _("Station name"), sizeof(r->label));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  strlcpy(r->value.text, d->draft, sizeof(r->value.text));
}

/* The media volume, a level the owner steps in place, as Audio tells it
 * on its topic; a dash before it does (a level then would be a volume
 * the owner steps from that Audio does not have), replaced by the level
 * in place
 */

static void show_volume(FAR struct netradio_app_s *d,
                        FAR pnut_ui_detail_t *dt)
{
  FAR pnut_ui_item_t *it;

  if (!d->info_known)
    {
      it = show_item(dt, _("Volume"), SHOW_NONE);
      it->id = NETRADIO_ITEM_VOLUME;
      return;
    }

  it = &dt->items[dt->items_count++];
  it->id = NETRADIO_ITEM_VOLUME;
  strlcpy(it->label, _("Volume"), sizeof(it->label));
  it->which_value = PNUT_UI_ITEM_LEVEL_TAG;
  it->value.level.value = d->volume;
  it->value.level.max   = NETRADIO_VOLUME_MAX;
}

/* Playing: the station asked for, how its stream goes, the volume.  Its
 * items are the same from Connecting on, as long as the stream plays or
 * connects, a dash for a value not known yet (the volume, the bitrate,
 * the time played), so that what the stream does changes them in place
 * (Update) and the focus stays where the owner put it: the system UI
 * does not tell the app of a focus moved, and a Show would move it.
 * Stopped or failed, the bitrate and the time played go: that Show is
 * due anyway, its middle softkey and options changed.
 */

static void show_playing(FAR struct netradio_app_s *d,
                         FAR pnut_ui_show_request_t *in)
{
  FAR const struct netradio_station_s *st = &d->last.station;
  FAR const struct netradio_list_s *favs =
    netradio_app_list(d, NETRADIO_VIEW_FAVOURITES);
  FAR pnut_ui_detail_t *dt = &in->content.detail;
  FAR pnut_ui_item_t *it;
  char text[sizeof(dt->items[0].value.text)];
  bool active = netradio_app_active(d);
  bool sounds;
  int64_t played;
  uint32_t http;
  uint16_t why;
  int state;
  int i;

  d->shown = 0;
  state = netradio_app_state(d, &why, &http);
  netradio_name_title(st, _("Station"), in->title, sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;

  it = show_item(dt, _("Now"), show_state(state));
  it->id = NETRADIO_ITEM_STATE;

  if (state == NETRADIO_PLAY_FAILED)
    {
      show_why(why, http, text, sizeof(text));
      if (text[0] != '\0')
        {
          show_item(dt, _("Why"), text);
        }
    }

  show_volume(d, dt);

  if (active)
    {
      sounds = state == NETRADIO_PLAY_PLAYING ||
               state == NETRADIO_PLAY_BUFFERING;
      strlcpy(text, SHOW_NONE, sizeof(text));
      if (sounds && d->info.stream_kbps > 0)
        {
          show_kbps(d->info.stream_kbps, text, sizeof(text));
        }

      it = show_item(dt, _("Bitrate"), text);
      it->id = NETRADIO_ITEM_BITRATE;

      strlcpy(text, SHOW_NONE, sizeof(text));
      played = d->now(d->now_arg) - d->last.asked;
      if (sounds && d->last.asked > 0 && played >= 0)
        {
          show_minutes(played, text, sizeof(text));
        }

      it = show_item(dt, _("Played"), text);
      it->id = NETRADIO_ITEM_PLAYED;
    }

  netradio_name_tags(st->tags, text, sizeof(text));
  if (text[0] != '\0')
    {
      show_item(dt, _("Tags"), text);
    }

  if (!d->wifi && !active)
    {
      show_item(dt, _("Wi-Fi"), _("Connect to Wi-Fi to play radio"));
    }

  /* The focus on the item the owner last used, if it is shown; else on
   * the state, which is then the item last used, the focus being there
   * (the bitrate stopped: it does not take the focus back as it comes
   * again)
   */

  in->focus = NETRADIO_ITEM_STATE;
  for (i = 0; d->item != 0 && i < dt->items_count; i++)
    {
      if (dt->items[i].id == d->item)
        {
          in->focus = d->item;
        }
    }

  d->item = in->focus;

  strlcpy(in->middle, active ? _("Stop") : _("Play"), sizeof(in->middle));
  in->middle_off = !active && (!d->wifi || st->url[0] == '\0');

  if (st->url[0] != '\0')
    {
      if (netradio_store_find(favs->st, favs->count, st->url) >= 0)
        {
          show_option(in, NETRADIO_OPT_REMOVE, _("Remove from favourites"),
                      "f");
        }
      else
        {
          show_option(in, NETRADIO_OPT_ADD, _("Add to favourites"), "f");
        }
    }

  if (active)
    {
      show_option(in, NETRADIO_OPT_STOP, _("Stop"), "t");
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR struct netradio_list_s *netradio_app_list(FAR struct netradio_app_s *d,
                                              uint8_t view)
{
  return &d->lists[(view >= 1 && view <= NETRADIO_VIEWS ? view : 1) - 1];
}

void netradio_app_views(FAR struct netradio_app_s *d,
                        FAR pnut_ui_views_t *v)
{
  int i;

  memset(v, 0, sizeof(*v));
  for (i = 0; i < NETRADIO_VIEWS; i++)
    {
      v->views[i].id = i + 1;
      strlcpy(v->views[i].label, show_view_name(i + 1),
              sizeof(v->views[i].label));
    }

  strlcpy(v->views[0].icon, "netradio", sizeof(v->views[0].icon));
  strlcpy(v->views[2].icon, "pin", sizeof(v->views[2].icon));
  v->views[2].has_count = true;
  v->views[2].count = netradio_app_list(d, NETRADIO_VIEW_FAVOURITES)->count;
  v->views_count = NETRADIO_VIEWS;
  v->view = d->view;
}

int netradio_app_state(FAR struct netradio_app_s *d, FAR uint16_t *why,
                       FAR uint32_t *http)
{
  *why  = 0;
  *http = 0;
  if (!d->asked)
    {
      return NETRADIO_PLAY_NONE;
    }

  if (d->why != 0)
    {
      *why = d->why;
      return NETRADIO_PLAY_FAILED;
    }

  if (d->stopping)
    {
      return NETRADIO_PLAY_STOPPED;
    }

  if (d->waiting)
    {
      return NETRADIO_PLAY_CONNECTING;
    }

  /* Audio's answer may come before the topic tells of the stream: it
   * connects until the topic has told of it once
   */

  if (d->last.handle == 0)
    {
      return NETRADIO_PLAY_STOPPED;
    }

  if (!d->info_known || d->info.stream != d->last.handle)
    {
      return d->heard ? NETRADIO_PLAY_STOPPED : NETRADIO_PLAY_CONNECTING;
    }

  switch (d->info.stream_state)
    {
      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING:
        return NETRADIO_PLAY_CONNECTING;

      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING:
        return NETRADIO_PLAY_PLAYING;

      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING:
        return NETRADIO_PLAY_BUFFERING;

      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED:
        *why  = d->info.stream_reason;
        *http = d->info.stream_http;
        return NETRADIO_PLAY_FAILED;

      default:
        return NETRADIO_PLAY_STOPPED;
    }
}

bool netradio_app_active(FAR struct netradio_app_s *d)
{
  uint32_t http;
  uint16_t why;
  int state = netradio_app_state(d, &why, &http);

  return state == NETRADIO_PLAY_CONNECTING ||
         state == NETRADIO_PLAY_PLAYING ||
         state == NETRADIO_PLAY_BUFFERING;
}

void netradio_app_row(FAR struct netradio_app_s *d, uint8_t view, int i,
                      FAR pnut_ui_row_t *row)
{
  FAR const struct netradio_station_s *st =
    &netradio_app_list(d, view)->st[i];
  char rate[24];
  char tags[sizeof(row->detail)];
  size_t room;
  size_t cap;
  bool marked;
  bool named;

  memset(row, 0, sizeof(*row));
  row->id = i + 1;
  named = netradio_name_title(st, _("Station"), row->title,
                              sizeof(row->title));

  /* Its second line: its tags (unless the title is made of them) and its
   * bitrate, when the directory knows it: "jazz, smooth · 128 kbps"
   */

  rate[0] = '\0';
  if (st->bitrate > 0)
    {
      show_kbps(st->bitrate, rate, sizeof(rate));
    }

  marked = netradio_app_active(d) &&
           strcmp(st->url, d->last.station.url) == 0;
  tags[0] = '\0';
  room = sizeof(row->detail) - strlen(rate) -
         (rate[0] != '\0' ? strlen(SHOW_DOT) : 0);
  cap  = marked ? SHOW_TAGS_MARKED : rate[0] != '\0' ? SHOW_TAGS_RATE :
         SHOW_TAGS_ALONE;
  room = room < cap ? room : cap;
  if (named && room > 4)
    {
      netradio_name_tags(st->tags, tags, room);
    }

  strlcpy(row->detail, tags, sizeof(row->detail));
  if (tags[0] != '\0' && rate[0] != '\0')
    {
      strlcat(row->detail, SHOW_DOT, sizeof(row->detail));
    }

  strlcat(row->detail, rate, sizeof(row->detail));

  if (marked)
    {
      row->which_value = PNUT_UI_ROW_TEXT_TAG;
      strlcpy(row->value.text, _("Playing"), sizeof(row->value.text));
    }
}

void netradio_app_build(FAR struct netradio_app_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = d->screen;
  switch (d->screen)
    {
      case NETRADIO_SCR_FORM:
        show_form(d, in);
        break;

      case NETRADIO_SCR_PLAYING:
        show_playing(d, in);
        break;

      default:
        show_view(d, in);
        break;
    }
}

void netradio_app_build_full(FAR struct netradio_app_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = NETRADIO_SCR_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(in->content.confirm.question, _("Favourites are full"),
          sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.detail,
          _("They hold 50 stations. Remove one to add another."),
          sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, _("OK"),
          sizeof(in->content.confirm.confirm));
}
