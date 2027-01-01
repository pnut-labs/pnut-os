/****************************************************************************
 * pnut-os/src/apps/messages/msg_whole.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A message read whole: Enter on a bubble reads its message again and shows
 * it in the Editor's read-only mode (a bubble holds 320 bytes of up to
 * 1530).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "msgapp.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* A message read whole shown: the Editor's read-only mode, its text
 * written after the Show (kept: not while the one before is written)
 */

void msgapp_show_whole(FAR struct msgapp_s *d)
{
  uint8_t was = d->screen;
  int ret;

  msgapp_build_whole(d);
  d->screen = MSGAPP_MESSAGE;
  ret = edtext_show(&d->ed, &d->show, d->whole, strlen(d->whole));
  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "whole", ret);
      d->screen = was;            /* Not sent: still what it was */
    }
}

/* The text written down (or not): a message to read whole that waited
 * for it now read (from the thread), or shown again (Shown meanwhile)
 */

void msgapp_written(FAR struct edtext_s *ed, int status)
{
  FAR struct msgapp_s *d = ed->arg;

  if (status != PNUT_STATUS_OK)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "text not written", status);
    }

  if (!d->whole_wait)
    {
      return;
    }

  d->whole_wait = false;
  if (d->screen == MSGAPP_THREAD)
    {
      d->whole_owed = true;
      msgapp_whole_next(d);
    }
  else if (d->screen == MSGAPP_MESSAGE)
    {
      msgapp_show_whole(d);
    }
}

/* A message to read whole asked while another read was out: read now */

void msgapp_whole_next(FAR struct msgapp_s *d)
{
  if (d->whole_owed && d->reading == 0)
    {
      d->whole_owed  = false;
      d->whole_pages = 0;
      msgapp_read(d, MSGAPP_READ_WHOLE, d->whole_after);
    }
}

/* A page read for the message to read whole: shown once found, from the
 * thread still on screen with no question over it; else the next page,
 * while it may still come
 */

void msgapp_whole_page(FAR struct msgapp_s *d,
                       FAR const pnut_messages_page_t *out)
{
  int i;

  for (i = 0; i < out->messages_count; i++)
    {
      if ((uint32_t)out->messages[i].id != d->whole_row)
        {
          continue;
        }

      d->reading = 0;
      if (d->screen == MSGAPP_THREAD && d->ed.writing)
        {
          d->whole_wait = true;   /* Read again once the text is down */
        }
      else if (d->screen == MSGAPP_THREAD && d->asking == 0)
        {
          strlcpy(d->whole, out->messages[i].text, sizeof(d->whole));
          msgapp_show_whole(d);
        }

      msgapp_whole_next(d);
      return;
    }

  if (d->screen == MSGAPP_THREAD && out->more &&
      out->messages_count > 0 &&
      ++d->whole_pages < MSGAPP_WHOLE_PAGES)
    {
      msgapp_read_page(d, out->messages[out->messages_count - 1].id);
      return;
    }

  d->reading = 0;
  if (d->screen == MSGAPP_THREAD)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "message to read not found");
    }

  msgapp_whole_next(d);
}

/* Enter on a bubble: its message read again, whole, from the page that
 * starts with it, after the next newer bubble's (the newest held's: after
 * the last dropped for older pages, else from the newest, on through
 * pages while new ones came since); once the read out is done
 */

void msgapp_open_whole(FAR struct msgapp_s *d, uint32_t row)
{
  int k = msgapp_seen_find(d, row);

  if (k < 0 || d->screen != MSGAPP_THREAD || d->loading ||
      d->asking != 0)
    {
      return;                     /* Not the thread's, or it is left */
    }

  d->whole_row   = row;
  d->whole_after = k + 1 < d->nseen ? d->seen[k + 1].id :
                   d->newer ? d->dropped : 0;
  d->whole_owed  = true;
  msgapp_whole_next(d);
}

void msgapp_build_whole(FAR struct msgapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_MESSAGE;
  words_cut(msgapp_name(&d->thread), in->title, sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in->content.editor.size = strlen(d->whole);
  in->content.editor.read_only = true;
}

/* Back: the thread again, its newest (a read out dropped) */

void msgapp_whole_input(FAR struct msgapp_s *d,
                        FAR const pnut_ui_input_t *in)
{
  if (in->action == PNUT_UI_INPUT_ACTION_BACK &&
      d->screen == MSGAPP_MESSAGE)
    {
      d->whole_owed = false;
      d->whole_wait = false;
      msgapp_drop_read(d);
      msgapp_read(d, MSGAPP_READ_SHOW, 0);
    }
}
