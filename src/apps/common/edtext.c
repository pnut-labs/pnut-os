/****************************************************************************
 * pnut-os/src/apps/common/edtext.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's side of the Editor's text (edtext.h): written down after the
 * Show, read back after an Edited, a chunk per call, each sent as the one
 * before is answered.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "edtext.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void edtext_write_next(FAR struct edtext_s *ed);
static void edtext_ask(FAR struct edtext_s *ed);

/* The writing done, as it went */

static void edtext_write_end(FAR struct edtext_s *ed, int status)
{
  ed->writing = false;
  ed->out = NULL;
  explicit_bzero(ed->req.text.bytes, sizeof(ed->req.text.bytes));
  if (ed->written != NULL)
    {
      ed->written(ed, status);
    }
}

static void edtext_chunk_done(FAR struct pnut_ui_client_s *client,
                              int status, FAR const pnut_ui_reply_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct edtext_s *ed = arg;

  if (status != PNUT_STATUS_OK)
    {
      edtext_write_end(ed, status);
      return;
    }

  edtext_write_next(ed);
}

/* The next chunk down, or the writing done */

static void edtext_write_next(FAR struct edtext_s *ed)
{
  uint32_t n = ed->outlen - ed->sent;
  int ret;

  if (n == 0)
    {
      edtext_write_end(ed, PNUT_STATUS_OK);
      return;
    }

  n = n < EDTEXT_CHUNK ? n : EDTEXT_CHUNK;
  memset(&ed->req, 0, sizeof(ed->req));
  ed->req.screen = ed->screen;
  ed->req.offset = ed->sent;
  ed->req.text.size = n;
  memcpy(ed->req.text.bytes, ed->out + ed->sent, n);
  ed->sent += n;

  ret = pnut_ui_text(ed->ui, &ed->req, EDTEXT_TIMEOUT, edtext_chunk_done,
                     ed);
  if (ret < 0)
    {
      edtext_write_end(ed, PNUT_STATUS_UNAVAILABLE);
    }
}

static void edtext_shown(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct edtext_s *ed = arg;

  if (status != PNUT_STATUS_OK)
    {
      edtext_write_end(ed, status);
      return;
    }

  edtext_write_next(ed);
}

/* The reading done, as it went */

static void edtext_read_end(FAR struct edtext_s *ed, int status)
{
  pnut_ui_edited_t ev = ed->ev;

  ed->reading = false;
  if (ed->read != NULL)
    {
      ed->read(ed, status, &ev, status == PNUT_STATUS_OK ? ed->buf : NULL,
               status == PNUT_STATUS_OK ? ed->got : 0);
    }
}

static void edtext_chunk_read(FAR struct pnut_ui_client_s *client,
                              int status,
                              FAR const pnut_ui_text_chunk_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct edtext_s *ed = arg;

  ed->asked = false;
  if (!ed->reading)
    {
      return;
    }

  /* An answer for a text replaced since: the new one from its start */

  if (ed->asked_serial != ed->ev.serial)
    {
      edtext_ask(ed);
      return;
    }

  if (status != PNUT_STATUS_OK)
    {
      edtext_read_end(ed, status);
      return;
    }

  /* A chunk that is not the next of the text sent up ends it */

  if (out->size != ed->ev.size || out->text.size == 0 ||
      out->text.size > ed->ev.size - ed->got)
    {
      edtext_read_end(ed, PNUT_STATUS_INVALID);
      return;
    }

  memcpy(ed->buf + ed->got, out->text.bytes, out->text.size);
  ed->got += out->text.size;
  if (ed->got == ed->ev.size)
    {
      ed->buf[ed->got] = '\0';
      edtext_read_end(ed, PNUT_STATUS_OK);
      return;
    }

  edtext_ask(ed);
}

/* The next chunk asked */

static void edtext_ask(FAR struct edtext_s *ed)
{
  pnut_ui_read_text_request_t in;

  memset(&in, 0, sizeof(in));
  in.serial = ed->ev.serial;
  in.offset = ed->got;
  if (pnut_ui_read_text(ed->ui, &in, EDTEXT_TIMEOUT, edtext_chunk_read,
                        ed) < 0)
    {
      edtext_read_end(ed, PNUT_STATUS_UNAVAILABLE);
      return;
    }

  ed->asked = true;
  ed->asked_serial = in.serial;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void edtext_init(FAR struct edtext_s *ed, FAR struct pnut_ui_client_s *ui,
                 FAR char *buf, size_t size, edtext_written_t written,
                 edtext_read_t read, FAR void *arg)
{
  memset(ed, 0, sizeof(*ed));
  ed->ui      = ui;
  ed->buf     = buf;
  ed->size    = size;
  ed->written = written;
  ed->read    = read;
  ed->arg     = arg;
}

int edtext_show(FAR struct edtext_s *ed, FAR pnut_ui_show_request_t *in,
                FAR const char *text, size_t len)
{
  int ret;

  if (len > EDTEXT_MAX ||
      in->which_content != PNUT_UI_SHOW_REQUEST_EDITOR_TAG)
    {
      return -EINVAL;
    }

  if (ed->writing)
    {
      return -EBUSY;
    }

  in->content.editor.size = len;
  ret = pnut_ui_show(ed->ui, in, EDTEXT_TIMEOUT, edtext_shown, ed);
  if (ret < 0)
    {
      return ret;
    }

  ed->writing = true;
  ed->out     = text;
  ed->outlen  = len;
  ed->sent    = 0;
  ed->screen  = in->screen;
  return 0;
}

int edtext_edited(FAR struct edtext_s *ed, FAR const pnut_ui_edited_t *ev)
{
  ed->ev      = *ev;
  ed->got     = 0;
  ed->reading = true;
  if (ev->size >= ed->size)       /* Room for the NUL too; never wraps */
    {
      edtext_read_end(ed, PNUT_STATUS_INVALID);
      return -E2BIG;
    }

  if (ev->size == 0)
    {
      ed->buf[0] = '\0';
      edtext_read_end(ed, PNUT_STATUS_OK);
      return 0;
    }

  if (ed->asked)
    {
      return 0;                   /* Asked once the one out is answered */
    }

  edtext_ask(ed);
  return ed->reading || ed->got == ev->size ? 0 : -ENOTCONN;
}

bool edtext_busy(FAR const struct edtext_s *ed)
{
  return ed->writing || ed->reading;
}
