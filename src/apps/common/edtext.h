/****************************************************************************
 * pnut-os/src/apps/common/edtext.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_COMMON_EDTEXT_H
#define __PNUT_OS_APPS_COMMON_EDTEXT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/ui.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An app's side of the system UI's Editor (RFC 0037, ui.proto's UiEditor):
 * its text written down after its Show, chunk by chunk with Text, one
 * call at a time; and the text an Edited event sends up read back with
 * ReadText, chunk by chunk, into the app's buffer.  For the apps that show
 * long texts: Notes, Files' read-only text files, Messages' long message.
 *
 * One writing and one reading at a time.  A newer Edited takes the place
 * of the reading not done: its answers are dropped, and the new text read
 * from its start.  The text being written must stay as it is until the
 * writing is done (written).  Neither logs the text.
 */

#define EDTEXT_MAX      32768     /* A text's bytes, at most */
#define EDTEXT_CHUNK \
  sizeof(((FAR pnut_ui_text_request_t *)0)->text.bytes)
#define EDTEXT_TIMEOUT  5000      /* A call's, ms */

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct edtext_s;

/* All of the text written (OK), or a call failed (its status: the Show's
 * refused, a chunk's, the connection's): the Editor then shows nothing
 * of it
 */

typedef CODE void (*edtext_written_t)(FAR struct edtext_s *ed, int status);

/* A text sent up read (OK): all of it in the buffer, NUL ended, with the
 * event that sent it (its screen, why, cursor); or the reading failed (a
 * status: NOTFOUND when a newer one replaced it at the system UI, INVALID
 * for one past the buffer), text NULL
 */

typedef CODE void (*edtext_read_t)(FAR struct edtext_s *ed, int status,
                                   FAR const pnut_ui_edited_t *ev,
                                   FAR const char *text, size_t len);

struct edtext_s
{
  FAR struct pnut_ui_client_s *ui;
  edtext_written_t written;
  edtext_read_t read;
  FAR void *arg;                  /* The app's */

  /* Writing: the text, its bytes, those sent, its screen */

  FAR const char *out;
  uint32_t outlen;
  uint32_t sent;
  uint32_t screen;
  bool writing;

  /* Reading: into the app's buffer (size bytes, the NUL's included), the
   * event read for, the bytes come; whether a ReadText is out, and for
   * which serial
   */

  FAR char *buf;
  size_t size;
  pnut_ui_edited_t ev;
  uint32_t got;
  bool reading;
  bool asked;
  uint32_t asked_serial;

  pnut_ui_text_request_t req;     /* A chunk's, 3 KB */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: edtext_init
 *
 * Description:
 *   Over an app's connection to the system UI, with its buffer for the
 *   text read (size bytes: EDTEXT_MAX + 1 takes any), and what it is told.
 *
 ****************************************************************************/

void edtext_init(FAR struct edtext_s *ed, FAR struct pnut_ui_client_s *ui,
                 FAR char *buf, size_t size, edtext_written_t written,
                 edtext_read_t read, FAR void *arg);

/****************************************************************************
 * Name: edtext_show
 *
 * Description:
 *   Show an Editor with a text: in, its Show, filled by the app but for
 *   the Editor's size, which this sets; then the text written, chunk by
 *   chunk.  written is told once it is all down, or a call failed.
 *
 * Returned Value:
 *   0; -EINVAL for a text past EDTEXT_MAX or an Editor's Show missing;
 *   -EBUSY while another is being written; pnut_ui_show()'s error.
 *
 ****************************************************************************/

int edtext_show(FAR struct edtext_s *ed, FAR pnut_ui_show_request_t *in,
                FAR const char *text, size_t len);

/****************************************************************************
 * Name: edtext_edited
 *
 * Description:
 *   An Edited came: its text read back from its start, chunk by chunk;
 *   read is told once it is all in the buffer, or it failed.
 *
 * Returned Value:
 *   0; -E2BIG for a text the buffer cannot hold (read is told INVALID);
 *   pnut_ui_read_text()'s error.
 *
 ****************************************************************************/

int edtext_edited(FAR struct edtext_s *ed, FAR const pnut_ui_edited_t *ev);

/****************************************************************************
 * Name: edtext_busy
 *
 * Description:
 *   Whether a text is being written or read: an app answers Back or Done
 *   once its reading is done.
 *
 ****************************************************************************/

bool edtext_busy(FAR const struct edtext_s *ed);

#endif /* __PNUT_OS_APPS_COMMON_EDTEXT_H */
