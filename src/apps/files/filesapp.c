/****************************************************************************
 * pnut-os/src/apps/files/filesapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Files app (RFC 0037, the canvas's Files boards, F1 to F4, and its
 * note's missing designs): the volumes (F1, choice 3A), the SD card's
 * one row, as the storage topic says it is; a folder of the card (F2),
 * folders first, then files, each file's day and size; Empty for no
 * card, a card it can't read, a folder it can't open and an empty
 * folder.  Options (F3, choice 1B): Rename, Details, Delete, which asks
 * first; a folder is deleted under Busy, which Cancel stops.  Opening a
 * text file (.txt, .md, .csv, .log) up to 32 KB reads it in the Editor's
 * read-only mode (choice 2B); any other file, or one that can't be read
 * so, shows its Details.
 *
 * The card is read and changed on the loop's worker (filelist.c,
 * fileops.c): a listing, then its first page's sizes and dates; a page
 * the system UI asks for; a rename; a delete; a text file.  Names and
 * texts are never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>

#include "filesapp.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FILESAPP_CREDIT   8
#define FILESAPP_TIMEOUT  5000
#define FILESAPP_LEVEL    4       /* The Editor: catalogue level 4 */

/* Its strings, English, translated in its own domain, its id (RFC 0037):
 * as Messages' (msgapp.h); in a context, as the system UI's (text.h)
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)          gettext(s)
#else
#  define _(s)          (s)
#endif

#define C_(c, s)        filesapp_trc(c "\004" s, s)
#define NC_(c, s)       c "\004" s          /* Kept in a table */

/* A day and a time as rows and Details show them; the decimal separator
 * of sizes
 */

#define FILESAPP_T_DAY       C_("file-day", "%s %d %s")
#define FILESAPP_T_DAY_YEAR  C_("file-day-year", "%d %s %d")
#define FILESAPP_T_WHEN      C_("file-modified", "%s %d %s %d, %02d:%02d")
#define FILESAPP_T_SEP       C_("decimal-separator", ".")

/* Between the parts of a place, "SD card » Maps": the boards' "›" is
 * not among what the system UI draws (it looks like ">"); before a
 * place cut, an ellipsis
 */

#define FILESAPP_ARROW       " \xc2\xbb "
#define FILESAPP_ELLIPSIS    "\xe2\x80\xa6"

/* A place as a title: as much as the header shows beside the app's icon
 * and the page's number; a deeper one ends with its last folder alone
 */

#define FILESAPP_TITLE_MAX   20

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void filesapp_next(FAR struct filesapp_s *d);

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The short names, translated where they are used (RFC 0017), as the
 * system UI's
 */

static FAR const char * const g_weekdays[7] =
{
  NC_("weekday-short", "Sun"), NC_("weekday-short", "Mon"),
  NC_("weekday-short", "Tue"), NC_("weekday-short", "Wed"),
  NC_("weekday-short", "Thu"), NC_("weekday-short", "Fri"),
  NC_("weekday-short", "Sat")
};

static FAR const char * const g_months[12] =
{
  NC_("month-short", "Jan"), NC_("month-short", "Feb"),
  NC_("month-short", "Mar"), NC_("month-short", "Apr"),
  NC_("month-short", "May"), NC_("month-short", "Jun"),
  NC_("month-short", "Jul"), NC_("month-short", "Aug"),
  NC_("month-short", "Sep"), NC_("month-short", "Oct"),
  NC_("month-short", "Nov"), NC_("month-short", "Dec")
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A text in a context: its translation, or the English */

static FAR const char *filesapp_trc(FAR const char *key, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t = gettext(key);

  return t == key ? s : t;
#else
  return s;
#endif
}

static FAR const char *filesapp_trk(FAR const char *key)
{
  return filesapp_trc(key, strchr(key, '\004') + 1);
}

static char filesapp_sep(void)
{
  return FILESAPP_T_SEP[0];
}

/* A copy of src cut to size bytes on a character's edge */

static void filesapp_copy(FAR char *dst, FAR const char *src, size_t size)
{
  size_t len = strlen(src);

  if (len >= size)
    {
      len = size - 1;
      while (len > 0 && ((uint8_t)src[len] & 0xc0) == 0x80)
        {
          len--;                  /* Not inside a character */
        }
    }

  memcpy(dst, src, len);
  dst[len] = '\0';
}

/* A name cut as a row shows it, for a title or a question */

static void filesapp_short(FAR const char *name, FAR char *out)
{
  filesapp_copy(out, name, FILES_ROW_NAME + 1);
}

/* The system UI answered a request: a refusal is logged */

static void filesapp_done(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

static void filesapp_send(FAR struct filesapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, FILESAPP_TIMEOUT, filesapp_done,
                         d);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "show: %d", ret);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void filesapp_left(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void filesapp_leave(FAR struct filesapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  d->op.cancel = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, FILESAPP_TIMEOUT, filesapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void filesapp_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                            FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

static void filesapp_empty(FAR pnut_ui_show_request_t *in,
                           FAR const char *icon, FAR const char *heading,
                           FAR const char *text)
{
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  in->middle_off = true;
  strlcpy(in->content.empty.icon, icon, sizeof(in->content.empty.icon));
  strlcpy(in->content.empty.heading, heading,
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text, text, sizeof(in->content.empty.text));
}

/* What the card shows: as Storage found it, unless its calls failed */

static int filesapp_card(FAR struct filesapp_s *d)
{
  return d->card_gone ? FILES_NOCARD : files_state(&d->info, FILES_VOLUME);
}

static bool filesapp_at_root(FAR struct filesapp_s *d)
{
  return strcmp(d->path, d->root) == 0;
}

/* The folder the app is in: another one voids the question asked about a
 * name of the one left, whose sheet the next screen replaces
 */

static void filesapp_set_path(FAR struct filesapp_s *d,
                              FAR const char *path)
{
  if (strcmp(d->path, path) != 0)
    {
      d->asking = 0;
    }

  strlcpy(d->path, path, sizeof(d->path));
}

/* Whether the subject was listed in the folder the app is in */

static bool filesapp_subject_here(FAR struct filesapp_s *d)
{
  return strcmp(d->subject_dir, d->path) == 0;
}

/* The subject's path: in the folder it was listed in */

static int filesapp_subject_path(FAR struct filesapp_s *d, FAR char *out)
{
  int ret = snprintf(out, FILES_PATH_MAX, "%s/%s", d->subject_dir,
                     d->subject);

  return ret < 0 || ret >= FILES_PATH_MAX ? -ENAMETOOLONG : 0;
}

/* The listed rows: at most FILES_ROWS of the names */

static uint16_t filesapp_count(FAR struct filesapp_s *d)
{
  return d->list.count < FILES_ROWS ? d->list.count : FILES_ROWS;
}

/* A listed name's index, by its name, or -1 */

static int filesapp_find(FAR struct filesapp_s *d, FAR const char *name)
{
  uint16_t i;

  if (!d->listed || d->job == FILES_LIST)
    {
      return -1;
    }

  for (i = 0; i < filesapp_count(d); i++)
    {
      if (strcmp(files_name(&d->list, i), name) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* Busy over a listing slower than busy_ms (files.md) */

static void filesapp_busy_fired(FAR struct pnut_loop_s *loop,
                                FAR struct pnut_timer_s *timer,
                                FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  d->busy_timer = NULL;
  if (d->leaving || d->screen != FILESAPP_FOLDER ||
      !(d->job == FILES_LIST ||
        (d->job == FILES_DETAILS && d->detail_for == FILESAPP_FOR_SHOW)))
    {
      return;
    }

  filesapp_build_reading(d);
  filesapp_send(d);
}

static void filesapp_busy_stop(FAR struct filesapp_s *d)
{
  if (d->busy_timer != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->busy_timer);
      d->busy_timer = NULL;
    }
}

static void filesapp_busy_start(FAR struct filesapp_s *d)
{
  filesapp_busy_stop(d);
  if (pnut_timer_start(d->module.loop, d->busy_ms, 0, filesapp_busy_fired,
                       d, &d->busy_timer) < 0)
    {
      d->busy_timer = NULL;       /* No Busy: the listing still comes */
    }
}

/* The volumes (F1) */

static void filesapp_show_volumes(FAR struct filesapp_s *d)
{
  d->text_wanted = false;
  filesapp_busy_stop(d);
  filesapp_build_volumes(d);
  d->screen = FILESAPP_VOLUMES;
  filesapp_send(d);
}

/* The folder as it is now: its rows, or Empty for what it shows */

static void filesapp_show_folder(FAR struct filesapp_s *d)
{
  filesapp_busy_stop(d);
  filesapp_build_folder(d);
  d->screen = FILESAPP_FOLDER;
  filesapp_send(d);
}

/* A folder opened, or the one shown read again: shown once listed, with
 * focus focused (NULL: the first)
 */

static void filesapp_open(FAR struct filesapp_s *d, FAR const char *path,
                          FAR const char *focus)
{
  char want[FILES_PATH_MAX];

  strlcpy(want, path, sizeof(want));  /* path may be d->path */
  strlcpy(d->want, want, sizeof(d->want));
  d->text_wanted = false;
  strlcpy(d->focus, focus != NULL ? focus : "", sizeof(d->focus));
  d->want_set  = true;
  d->page_owed = false;
  d->details_owed = -1;
  d->screen    = FILESAPP_FOLDER;
  filesapp_next(d);
}

/* What a card or a folder that can't be listed shows, at once */

static void filesapp_open_state(FAR struct filesapp_s *d, int state)
{
  d->want_set  = false;
  d->page_owed = false;
  d->listed    = false;
  d->state     = (uint8_t)state;
  filesapp_set_path(d, d->root);
  filesapp_show_folder(d);
}

/* The folder above: its row of the one left focused; above the card's
 * root, the volumes
 */

static void filesapp_up(FAR struct filesapp_s *d)
{
  char path[FILES_PATH_MAX];
  FAR char *slash;

  if (filesapp_at_root(d) || d->state == FILES_NOCARD ||
      strlen(d->path) <= strlen(d->root))
    {
      d->want_set = false;
      filesapp_show_volumes(d);
      return;
    }

  strlcpy(path, d->path, sizeof(path));
  slash = strrchr(path, '/');
  *slash = '\0';
  filesapp_open(d, path, slash + 1);
}

/* A page of rows the system UI asked for: from the page read */

static void filesapp_rows(FAR struct filesapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_FOLDER;
  in->first = first;
  for (i = first; i < filesapp_count(d) && in->rows_count < FILESAPP_ROWS;
       i++)
    {
      filesapp_row(d, &in->rows[in->rows_count++], (uint16_t)i);
    }

  if (pnut_ui_rows(&d->ui, in, FILESAPP_TIMEOUT, filesapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

/* A page's sizes and dates read: the folder shown, a page answered, or
 * a name's Details shown
 */

static void filesapp_detailed(FAR struct files_s *f, int ret,
                              FAR void *arg)
{
  FAR struct filesapp_s *d = arg;
  FAR const struct files_detail_s *det;
  uint8_t why = d->detail_for;

  d->job = 0;
  if (d->want_set || d->leaving)
    {
      filesapp_next(d);           /* Another folder asked meanwhile */
      return;
    }

  if (ret < 0 && files_failed(ret, false) == FILES_NOCARD)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "card gone: %d", ret);
      d->card_gone = true;
      d->listed    = false;
      d->state     = FILES_NOCARD;
      d->page_owed = false;
      filesapp_show_folder(d);
      return;
    }

  switch (why)
    {
      case FILESAPP_FOR_SHOW:
        filesapp_show_folder(d);
        break;

      case FILESAPP_FOR_ROWS:
        filesapp_rows(d, d->list.first);
        break;

      default:
        /* Another name chosen meanwhile; or its Details asked, read
         * next and shown then
         */

        if (!d->details_wanted || d->details_owed >= 0)
          {
            break;
          }

        d->details_wanted = false;
        det = files_detail(f, d->list.first);
        memset(&d->subject_detail, 0, sizeof(d->subject_detail));
        if (det != NULL)
          {
            d->subject_detail = *det;
          }

        filesapp_build_details(d);
        d->screen = FILESAPP_DETAILS;
        filesapp_send(d);
        break;
    }

  filesapp_next(d);
}

/* Read count names' sizes and dates from first, for why */

static void filesapp_details(FAR struct filesapp_s *d, uint8_t why,
                             uint32_t first, uint32_t count)
{
  int ret;

  if (first + count > filesapp_count(d))
    {
      count = first < filesapp_count(d) ? filesapp_count(d) - first : 0;
    }

  d->detail_for = why;
  ret = files_start_details(d->module.loop, &d->list, (uint16_t)first,
                            (uint8_t)count, filesapp_detailed, d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "details: %d", ret);
      filesapp_detailed(&d->list, ret, d);
      return;
    }

  d->job = FILES_DETAILS;
}

/* A folder listed: its first page's details read, or what it shows */

static void filesapp_listed(FAR struct files_s *f, int ret, FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  d->job = 0;
  if (d->want_set || d->leaving)
    {
      filesapp_next(d);           /* Another folder asked meanwhile */
      return;
    }

  d->gen = d->gen % FILESAPP_GEN_MAX + 1;
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "list: %d", ret);
      d->listed = false;
      d->state  = (uint8_t)files_failed(ret, filesapp_at_root(d));
      d->card_gone = d->card_gone || d->state == FILES_NOCARD;
      filesapp_show_folder(d);
      filesapp_next(d);
      return;
    }

  d->listed = true;
  if (f->count == 0)
    {
      d->state = FILES_EMPTY;
      filesapp_show_folder(d);
      filesapp_next(d);
      return;
    }

  d->state = FILES_READY;
  filesapp_details(d, FILESAPP_FOR_SHOW, 0, FILESAPP_ROWS);
}

/* The next job: a folder asked for, then a page owed */

static void filesapp_next(FAR struct filesapp_s *d)
{
  int ret;
  int i;

  if (d->job != 0 || d->leaving)
    {
      return;
    }

  if (d->want_set)
    {
      /* A name's Details asked by its index in the listing dropped */

      d->want_set = false;
      d->listed   = false;
      d->details_owed = -1;
      filesapp_set_path(d, d->want);
      d->job = FILES_LIST;
      filesapp_busy_start(d);
      ret = files_start_list(d->module.loop, &d->list, d->path,
                             filesapp_listed, d);
      if (ret < 0)
        {
          filesapp_listed(&d->list, ret, d);
        }

      return;
    }

  if (d->page_owed)
    {
      d->page_owed = false;
      filesapp_details(d, FILESAPP_FOR_ROWS, d->page_first, FILESAPP_ROWS);
      return;
    }

  if (d->details_owed >= 0)
    {
      i = d->details_owed;
      d->details_owed = -1;
      filesapp_details(d, FILESAPP_FOR_DETAILS, (uint32_t)i, 1);
    }
}

/* A Confirm that says something; the folder read again after it, when
 * relist
 */

static void filesapp_say(FAR struct filesapp_s *d, FAR const char *question,
                         FAR const char *detail, bool relist)
{
  filesapp_build_confirm(d, FILESAPP_OPT_SAID, question, detail, _("OK"));
  d->relist_after = relist;
  filesapp_send(d);
}

/* The subject: the listed name at i, and the folder listed (the app's,
 * as an index is found only while no other is asked for).  Another name
 * voids Delete's question and Rename's Form about the one before, still
 * open perhaps (keys typed ahead): its Confirm deletes nothing, a name
 * committed in it renames nothing, never a name they did not name.
 */

static void filesapp_subject(FAR struct filesapp_s *d, int i)
{
  FAR const char *name = files_name(&d->list, (uint16_t)i);

  if (strcmp(d->subject, name) != 0 ||
      strcmp(d->subject_dir, d->path) != 0)
    {
      d->asking = d->asking == FILESAPP_OPT_DELETE ? 0 : d->asking;
      d->renaming = false;
    }

  strlcpy(d->subject, name, sizeof(d->subject));
  strlcpy(d->subject_dir, d->path, sizeof(d->subject_dir));
  d->subject_kind = d->list.entries[i].kind;
  memset(&d->subject_detail, 0, sizeof(d->subject_detail));
  d->details_wanted = false;      /* Details of another, not shown */
  d->text_wanted = false;         /* ... nor its text */
}

/* Details of the listed name at i: its size and date read first */

static void filesapp_open_details(FAR struct filesapp_s *d, int i)
{
  filesapp_subject(d, i);
  d->details_wanted = true;
  strlcpy(d->focus, d->subject, sizeof(d->focus));  /* Back: there */
  if (d->job != 0)
    {
      d->details_owed = (int16_t)i;   /* Once the page is read */
      return;
    }

  filesapp_details(d, FILESAPP_FOR_DETAILS, (uint32_t)i, 1);
}

/* A text written down to the Editor, or not */

static void filesapp_written(FAR struct edtext_s *ed, int status)
{
  FAR struct filesapp_s *d = ed->arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "text not written: %d",
               status);
    }
}

/* The subject, a text file, read in the Editor (choice 2B), its text
 * written down after the Show
 */

static void filesapp_show_text(FAR struct filesapp_s *d)
{
  int ret;

  filesapp_build_text(d);
  d->screen = FILESAPP_TEXT;
  ret = edtext_show(&d->ed, &d->show, d->text, d->text_len);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "text: %d", ret);
    }
}

/* A text file read: shown, unless another name or folder was chosen
 * meanwhile; one that could not be read so (over 32 KB, or gone), its
 * Details
 */

static void filesapp_text_read(FAR struct files_text_s *t, int ret,
                               FAR void *arg)
{
  FAR struct filesapp_s *d = arg;
  int i;

  if (d->leaving || !d->text_wanted)
    {
      return;
    }

  d->text_wanted = false;
  if (ret == OK)
    {
      d->text_len = files_text_lines(d->text, t->len);
      filesapp_show_text(d);
      return;
    }

  if (ret != -EFBIG)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "text: %d", ret);
    }

  i = filesapp_subject_here(d) ? filesapp_find(d, d->subject) : -1;
  if (i >= 0)
    {
      filesapp_open_details(d, i);
    }
}

/* A text file opened: read whole first; not while the one before is
 * read, or still written down to the Editor (the same buffer)
 */

static void filesapp_open_text(FAR struct filesapp_s *d, int i)
{
  char path[FILES_PATH_MAX];
  int ret;

  if (d->text_job.busy || d->ed.writing)
    {
      pnut_log(&d->module, PNUT_LOG_DEBUG, "a text is read: dropped");
      return;
    }

  filesapp_subject(d, i);
  strlcpy(d->focus, d->subject, sizeof(d->focus));  /* Back: there */
  d->text_wanted = true;
  ret = filesapp_subject_path(d, path);
  if (ret == OK)
    {
      ret = files_start_read_text(d->module.loop, &d->text_job, path,
                                  d->text, sizeof(d->text),
                                  filesapp_text_read, d);
    }

  if (ret < 0)
    {
      filesapp_text_read(&d->text_job, ret, d);
    }
}

static void filesapp_open_rename(FAR struct filesapp_s *d, uint8_t back)
{
  d->back = back;
  d->renaming = true;
  strlcpy(d->focus, d->subject, sizeof(d->focus));
  filesapp_build_rename(d);
  d->screen = FILESAPP_RENAME;
  filesapp_send(d);
}

/* Delete asks first, naming the file or the folder */

static void filesapp_ask_delete(FAR struct filesapp_s *d)
{
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char name[FILES_ROW_NAME + 1];

  filesapp_short(d->subject, name);
  snprintf(question, sizeof(question),
           d->subject_kind == FILES_DIR ?
           _("Delete the folder %s and everything in it?") :
           _("Delete %s?"), name);
  filesapp_build_confirm(d, FILESAPP_OPT_DELETE, question,
                         _("It is removed from the SD card. This "
                           "can\xe2\x80\x99t be undone."), _("Delete"));
  filesapp_send(d);
}

/* A delete done, stopped or failed: the folder read again, focused on
 * the name after it; a failure said first
 */

static void filesapp_removed(FAR struct files_op_s *o, int ret,
                             FAR void *arg)
{
  FAR struct filesapp_s *d = arg;
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char name[FILES_ROW_NAME + 1];

  if (d->leaving)
    {
      return;
    }

  if (ret < 0 && ret != -ECANCELED)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "delete: %d, after %u", ret,
               (unsigned)o->removed);
      filesapp_short(d->subject, name);
      snprintf(question, sizeof(question),
               _("Couldn\xe2\x80\x99t delete %s"), name);
      filesapp_say(d, question,
                   files_failed(ret, false) == FILES_NOCARD ?
                   _("The SD card can\xe2\x80\x99t be read. Was it taken "
                     "out?") :
                   _("Some of it may be left. Try again in a moment."),
                   true);
      return;
    }

  filesapp_open(d, d->path, d->focus);
}

/* The owner confirmed a delete: the focus goes to the name after it (or
 * before, for the last); a folder's delete shows Busy, which Cancel
 * stops
 */

static void filesapp_delete(FAR struct filesapp_s *d)
{
  char path[FILES_PATH_MAX];
  int i;
  int ret;

  /* The focus: a neighbour in the subject's folder, when it is shown */

  if (filesapp_subject_here(d))
    {
      i = filesapp_find(d, d->subject);
      d->focus[0] = '\0';
      if (i >= 0 && i + 1 < filesapp_count(d))
        {
          strlcpy(d->focus, files_name(&d->list, i + 1),
                  sizeof(d->focus));
        }
      else if (i > 0)
        {
          strlcpy(d->focus, files_name(&d->list, i - 1),
                  sizeof(d->focus));
        }
    }

  ret = filesapp_subject_path(d, path);
  if (ret < 0)
    {
      filesapp_removed(&d->op, ret, d);
      return;
    }

  ret = files_start_remove(d->module.loop, &d->op, path, filesapp_removed,
                           d);
  if (ret < 0)
    {
      filesapp_removed(&d->op, ret, d);
      return;
    }

  if (d->subject_kind == FILES_DIR)
    {
      filesapp_build_deleting(d);
      filesapp_send(d);
    }
}

/* The kind of a listed name, letters' case aside, or -1 */

static int filesapp_kind_of(FAR struct filesapp_s *d, FAR const char *name)
{
  uint16_t i;

  if (!d->listed || d->job == FILES_LIST)
    {
      return -1;
    }

  for (i = 0; i < filesapp_count(d); i++)
    {
      if (strcasecmp(files_name(&d->list, i), name) == 0)
        {
          return d->list.entries[i].kind;
        }
    }

  return -1;
}

/* A rename done: the folder read again, focused on it; or why not */

static void filesapp_renamed(FAR struct files_op_s *o, int ret,
                             FAR void *arg)
{
  FAR struct filesapp_s *d = arg;
  char detail[sizeof(((FAR pnut_ui_confirm_t *)0)->detail)];
  char name[FILES_ROW_NAME + 1];

  if (d->leaving)
    {
      return;
    }

  switch (ret)
    {
      case 0:
        filesapp_open(d, d->path, filesapp_subject_here(d) ? d->renamed :
                                                              d->focus);
        break;

      case -EEXIST:
        filesapp_short(d->renamed, name);
        snprintf(detail, sizeof(detail),
                 filesapp_subject_here(d) &&
                 filesapp_kind_of(d, d->renamed) == FILES_DIR ?
                 _("A folder named %s is already here.") :
                 _("A file named %s is already here."), name);
        filesapp_say(d, _("Name taken"), detail, false);
        break;

      case -EINVAL:
        filesapp_say(d, _("Can\xe2\x80\x99t use this name"),
                     _("A name can\xe2\x80\x99t start or end with a dot "
                       "or a space, or hold / \\ : * ? \" < > |."), false);
        break;

      default:
        pnut_log(&d->module, PNUT_LOG_WARNING, "rename: %d", ret);
        filesapp_say(d, _("Couldn\xe2\x80\x99t rename it"),
                     files_failed(ret, false) == FILES_NOCARD ?
                     _("The SD card can\xe2\x80\x99t be read. Was it taken "
                       "out?") : _("Try again in a moment."), false);
        break;
    }
}

/* Rename's name committed: renamed, unless it is the same or the Form
 * is no longer about the subject
 */

static void filesapp_text(FAR struct filesapp_s *d,
                          FAR const pnut_ui_text_t *t)
{
  char from[FILES_PATH_MAX];
  int ret;

  if (t->screen != FILESAPP_RENAME || t->row != FILESAPP_NAME_ROW ||
      t->live || !d->renaming || strcmp(t->text, d->subject) == 0)
    {
      return;
    }

  strlcpy(d->renamed, t->text, sizeof(d->renamed));
  ret = filesapp_subject_path(d, from);
  ret = ret < 0 ? ret : files_start_rename(d->module.loop, &d->op, from,
                                           t->text, filesapp_renamed, d);
  if (ret < 0)
    {
      filesapp_renamed(&d->op, ret, d);
    }
}

/* F1's row opened: the card's root, or what it shows */

static void filesapp_open_card(FAR struct filesapp_s *d)
{
  int state = filesapp_card(d);

  if (state != FILES_READY)
    {
      filesapp_open_state(d, state);
      return;
    }

  filesapp_open(d, d->root, NULL);
}

static void filesapp_back(FAR struct filesapp_s *d, uint32_t screen)
{
  switch (screen)
    {
      case FILESAPP_VOLUMES:
        filesapp_leave(d);
        break;

      case FILESAPP_FOLDER:
        filesapp_up(d);
        break;

      case FILESAPP_DETAILS:
      case FILESAPP_TEXT:
        filesapp_open(d, d->path, d->subject);
        break;

      case FILESAPP_RENAME:
        if (d->back == FILESAPP_DETAILS)
          {
            filesapp_build_details(d);
            d->screen = FILESAPP_DETAILS;
            filesapp_send(d);
          }
        else
          {
            filesapp_open(d, d->path, d->subject);
          }

        break;

      default:
        break;
    }
}

static void filesapp_option_chosen(FAR struct filesapp_s *d,
                                   FAR const pnut_ui_input_t *in)
{
  int i;

  if (in->screen == FILESAPP_FOLDER)
    {
      i = filesapp_index(d, in->row);
      if (i < 0)
        {
          return;
        }

      filesapp_subject(d, i);
      switch (in->option)
        {
          case FILESAPP_OPT_RENAME:
            filesapp_open_rename(d, FILESAPP_FOLDER);
            break;

          case FILESAPP_OPT_DETAILS:
            filesapp_open_details(d, i);
            break;

          case FILESAPP_OPT_DELETE:
            filesapp_ask_delete(d);
            break;

          default:
            break;
        }
    }
  else if (in->screen == FILESAPP_DETAILS)
    {
      if (in->option == FILESAPP_OPT_RENAME)
        {
          filesapp_open_rename(d, FILESAPP_DETAILS);
        }
      else if (in->option == FILESAPP_OPT_DELETE)
        {
          filesapp_ask_delete(d);
        }
    }
}

static void filesapp_input(FAR struct filesapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  char path[FILES_PATH_MAX];
  uint32_t asking = d->asking;
  int i;

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        filesapp_back(d, in->screen);
        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->screen == FILESAPP_VOLUMES &&
            in->row == FILESAPP_CARD_ROW)
          {
            filesapp_open_card(d);
            break;
          }

        i = in->screen == FILESAPP_FOLDER ? filesapp_index(d, in->row) :
                                            -1;
        if (i < 0)
          {
            break;
          }

        if (d->list.entries[i].kind == FILES_DIR)
          {
            if (files_join(&d->list, (uint16_t)i, path) == 0)
              {
                filesapp_open(d, path, NULL);
              }
          }
        else if (files_is_text(files_name(&d->list, (uint16_t)i)))
          {
            filesapp_open_text(d, i);       /* Choice 2B */
          }
        else
          {
            filesapp_open_details(d, i);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        filesapp_option_chosen(d, in);
        break;

      case PNUT_UI_INPUT_ACTION_CONFIRMED:
      case PNUT_UI_INPUT_ACTION_CANCELLED:
        if (in->screen != FILESAPP_SHEET)
          {
            break;
          }

        d->asking = 0;
        if (asking == FILESAPP_OPT_DELETE &&
            in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
          {
            filesapp_delete(d);
          }
        else if (asking == FILESAPP_OPT_SAID && d->relist_after)
          {
            d->relist_after = false;
            filesapp_open(d, d->path, d->focus);
          }
        else if (asking == 0 && d->op.busy &&
                 in->action == PNUT_UI_INPUT_ACTION_CANCELLED)
          {
            d->op.cancel = true;  /* Busy's Cancel: stops at the next */
          }

        break;

      default:
        break;
    }
}

/* The screen it is on, shown again (Shown): a folder read again; while
 * a folder is deleted, the folder as listed, and Busy over it again
 */

static void filesapp_again(FAR struct filesapp_s *d)
{
  bool deleting = d->op.busy && d->op.op == FILES_REMOVE &&
                  d->subject_kind == FILES_DIR;

  d->asking = 0;
  switch (d->screen)
    {
      case FILESAPP_VOLUMES:
        filesapp_show_volumes(d);
        break;

      case FILESAPP_FOLDER:
        if (deleting && d->job != FILES_LIST)
          {
            filesapp_show_folder(d);    /* Read again once deleted */
          }
        else if (d->listed || d->state == FILES_READY ||
                 d->state == FILES_EMPTY || d->state == FILES_CANTOPEN)
          {
            filesapp_open(d, d->path, d->focus);
          }
        else
          {
            filesapp_show_folder(d);
          }

        break;

      case FILESAPP_DETAILS:
        filesapp_build_details(d);
        filesapp_send(d);
        break;

      case FILESAPP_RENAME:
        filesapp_build_rename(d);
        filesapp_send(d);
        break;

      case FILESAPP_TEXT:
        if (!d->ed.writing)
          {
            filesapp_show_text(d);
          }

        break;

      default:
        break;
    }

  if (deleting)
    {
      filesapp_build_deleting(d);
      filesapp_send(d);
    }
}

static void filesapp_page(FAR struct filesapp_s *d,
                          FAR const pnut_ui_page_needed_t *p)
{
  if (p->screen != FILESAPP_FOLDER)
    {
      return;
    }

  if (d->job != 0)
    {
      d->page_owed  = true;       /* Answered once the job is done */
      d->page_first = p->first;
      return;
    }

  filesapp_details(d, FILESAPP_FOR_ROWS, p->first, FILESAPP_ROWS);
}

static void filesapp_event(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        if (!d->welcomed)
          {
            d->welcomed = true;
            filesapp_show_volumes(d);
          }

        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        filesapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        filesapp_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        filesapp_page(d, &ev->kind.page);
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        filesapp_again(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        filesapp_leave(d);
        break;

      default:
        break;
    }
}

static void filesapp_opened(FAR struct pnut_ui_client_s *client, int status,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void filesapp_ui_state(FAR struct pnut_ui_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct filesapp_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected)
    {
      if (d->ui_open)
        {
          pnut_log(&d->module, PNUT_LOG_INFO, "the system UI went");
          pnut_loop_stop(d->module.loop, 0);
        }

      return;
    }

  d->ui_open = true;
  memset(&in, 0, sizeof(in));
  in.level = FILESAPP_LEVEL;
  if (pnut_ui_open(client, &in, FILESAPP_CREDIT, FILESAPP_TIMEOUT,
                   filesapp_opened, filesapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* The storage topic: the card's state, F1's row shown again */

static void filesapp_storage(FAR struct pnut_storage_info_reader_s *reader,
                             FAR const pnut_storage_info_t *msg,
                             FAR void *arg)
{
  FAR struct filesapp_s *d = arg;

  d->info = *msg;
  if (d->welcomed && !d->leaving && d->screen == FILESAPP_VOLUMES)
    {
      filesapp_show_volumes(d);
    }
}

/* The owner's zone, for which year it is now */

static void filesapp_timed(FAR struct pnut_time_change_reader_s *reader,
                           FAR const pnut_time_change_t *msg,
                           FAR void *arg)
{
  FAR struct filesapp_s *d = arg;
  struct pnut_tz_s tz;

  if (pnut_tz_parse(msg->rule, &tz) == 0)
    {
      d->tz = tz;
    }
}

static int filesapp_start(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct filesapp_s *d = (FAR struct filesapp_s *)module;
  int ret;

  ret = pnut_ui_connect(loop, FILESAPP_UI, filesapp_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  /* Without the topics: no card shown, this year's in UTC */

  if (pnut_storage_info_subscribe(loop, filesapp_storage, d,
                                  &d->storage) >= 0)
    {
      d->storage_open = true;
    }
  else
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no storage topic");
    }

  if (pnut_time_change_subscribe(loop, filesapp_timed, d, &d->time) >= 0)
    {
      d->time_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void filesapp_stop(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct filesapp_s *d = (FAR struct filesapp_s *)module;

  filesapp_busy_stop(d);
  if (d->storage_open)
    {
      pnut_storage_info_unsubscribe(&d->storage);
      d->storage_open = false;
    }

  if (d->time_open)
    {
      pnut_time_change_unsubscribe(&d->time);
      d->time_open = false;
    }

  pnut_ui_disconnect(&d->ui);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void filesapp_init(FAR struct filesapp_s *d, FAR const char *root)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "files-app";
  d->module.start = filesapp_start;
  d->module.stop  = filesapp_stop;
  d->busy_ms      = FILESAPP_BUSY_MS;
  d->now          = time;
  d->details_owed = -1;
  strlcpy(d->root, root != NULL ? root : FILES_ROOT, sizeof(d->root));
  strlcpy(d->path, d->root, sizeof(d->path));
  pnut_tz_parse("UTC0", &d->tz);
  edtext_init(&d->ed, &d->ui, NULL, 0, filesapp_written, NULL, d);
}

void filesapp_day(FAR struct filesapp_s *d, int64_t at, int64_t now,
                  FAR char *buf, size_t size)
{
  time_t t = (time_t)at;
  struct tm a;
  struct tm n;

  gmtime_r(&t, &a);               /* The card's wall time */
  pnut_tz_local(&d->tz, (time_t)now, &n, NULL);
  if (a.tm_year == n.tm_year)
    {
      snprintf(buf, size, FILESAPP_T_DAY,
               filesapp_trk(g_weekdays[a.tm_wday % 7]), a.tm_mday,
               filesapp_trk(g_months[a.tm_mon % 12]));
    }
  else
    {
      snprintf(buf, size, FILESAPP_T_DAY_YEAR, a.tm_mday,
               filesapp_trk(g_months[a.tm_mon % 12]), a.tm_year + 1900);
    }
}

void filesapp_when(FAR struct filesapp_s *d, int64_t at, FAR char *buf,
                   size_t size)
{
  time_t t = (time_t)at;
  struct tm a;

  gmtime_r(&t, &a);               /* The card's wall time */
  snprintf(buf, size, FILESAPP_T_WHEN,
           filesapp_trk(g_weekdays[a.tm_wday % 7]), a.tm_mday,
           filesapp_trk(g_months[a.tm_mon % 12]), a.tm_year + 1900,
           a.tm_hour, a.tm_min);
}

void filesapp_where(FAR struct filesapp_s *d, FAR const char *path,
                    FAR char *buf, size_t size)
{
  char full[FILES_PATH_MAX * 2];
  FAR const char *rel = path;
  FAR const char *last;
  size_t len = strlen(d->root);
  size_t n;

  if (strncmp(path, d->root, len) == 0)
    {
      rel = path + len;
    }

  /* The card, then each folder below it */

  n = strlcpy(full, _("SD card"), sizeof(full));
  while (*rel == '/')
    {
      rel++;
    }

  while (*rel != '\0' && n < sizeof(full))
    {
      len = strcspn(rel, "/");
      n += snprintf(full + n, sizeof(full) - n, "%s%.*s", FILESAPP_ARROW,
                    (int)len, rel);
      rel += len;
      while (*rel == '/')
        {
          rel++;
        }
    }

  if (n < size && n < sizeof(full))
    {
      strlcpy(buf, full, size);
      return;
    }

  /* Too long: the last folder alone, after an ellipsis */

  last = strrchr(path, '/');
  last = last != NULL ? last + 1 : path;
  n = strlcpy(buf, FILESAPP_ELLIPSIS FILESAPP_ARROW, size);
  if (n < size)
    {
      filesapp_copy(buf + n, last, size - n);
    }
}

void filesapp_row(FAR struct filesapp_s *d, FAR pnut_ui_row_t *row,
                  uint16_t i)
{
  FAR const struct files_detail_s *det = files_detail(&d->list, i);

  memset(row, 0, sizeof(*row));
  row->id = (d->gen << FILESAPP_ROW_BITS) | (i + 1);
  files_row_name(&d->list, i, row->title);
  if (d->list.entries[i].kind == FILES_DIR)
    {
      strlcpy(row->lead, "files", sizeof(row->lead));   /* F2's folder */
      strlcpy(row->detail, _("Folder"), sizeof(row->detail));
      return;
    }

  strlcpy(row->lead, "file", sizeof(row->lead));
  if (det != NULL && det->ok)
    {
      filesapp_day(d, det->modified, (int64_t)d->now(NULL), row->detail,
                   sizeof(row->detail));
      row->which_value = PNUT_UI_ROW_TEXT_TAG;
      files_size_text(det->size, filesapp_sep(), row->value.text,
                      sizeof(row->value.text));
    }
}

int filesapp_index(FAR struct filesapp_s *d, uint32_t row)
{
  uint32_t i = (row & ((1 << FILESAPP_ROW_BITS) - 1)) - 1;

  /* Not while a folder is listed: the names are the worker's; nor while
   * another is asked for: the row is of the folder left
   */

  if (d->job == FILES_LIST || d->want_set || !d->listed ||
      d->state != FILES_READY ||
      (row >> FILESAPP_ROW_BITS) != d->gen || i >= filesapp_count(d))
    {
      return -1;
    }

  return (int)i;
}

void filesapp_build_volumes(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_row_t *row = &in->content.list.rows[0];
  pb_size_t v;
  uint32_t mb;

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_VOLUMES;
  strlcpy(in->title, _("Files"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = 1;
  in->content.list.rows_count = 1;
  in->focus = FILESAPP_CARD_ROW;

  row->id = FILESAPP_CARD_ROW;
  strlcpy(row->lead, "sd-card", sizeof(row->lead));
  strlcpy(row->title, _("SD card"), sizeof(row->title));
  switch (filesapp_card(d))
    {
      case FILES_READY:
        mb = 0;
        for (v = 0; v < d->info.volumes_count; v++)
          {
            if (strcmp(d->info.volumes[v].name, FILES_VOLUME) == 0)
              {
                mb = d->info.volumes[v].size_mb;
              }
          }

        files_size_text((uint64_t)mb << 20, filesapp_sep(), row->detail,
                        sizeof(row->detail));
        row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
        break;

      case FILES_CANTREAD:
        strlcpy(row->detail, _("Can\xe2\x80\x99t read"),
                sizeof(row->detail));
        break;

      default:
        strlcpy(row->detail, _("Not in"), sizeof(row->detail));
        break;
    }
}

void filesapp_build_folder(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_list_t *list = &in->content.list;
  int focus;
  uint16_t i;

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_FOLDER;
  filesapp_where(d, d->path, in->title, FILESAPP_TITLE_MAX + 1);

  switch (d->state)
    {
      case FILES_NOCARD:
        filesapp_empty(in, "sd-card", _("No SD card"),
                       _("Put a card in and restart the phone. It looks "
                         "for a card only as it starts."));
        return;

      case FILES_CANTREAD:
        filesapp_empty(in, "sd-card", _("Can\xe2\x80\x99t read this card"),
                       _("It isn\xe2\x80\x99t FAT, or it failed. Files "
                         "never formats a card."));
        return;

      case FILES_CANTOPEN:
        filesapp_empty(in, "files", _("Can\xe2\x80\x99t open this folder"),
                       _("It may have been removed. Go back and try "
                         "again."));
        return;

      case FILES_EMPTY:
        filesapp_empty(in, "files", _("Empty folder"),
                       _("Copy files here from a computer."));
        return;

      default:
        break;
    }

  filesapp_option(in, FILESAPP_OPT_RENAME, _("Rename"), "r");
  filesapp_option(in, FILESAPP_OPT_DETAILS, _("Details"), "i");
  filesapp_option(in, FILESAPP_OPT_DELETE, _("Delete"), "x");

  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  list->count = filesapp_count(d);
  for (i = 0; i < filesapp_count(d) && i < FILESAPP_ROWS; i++)
    {
      filesapp_row(d, &list->rows[i], i);
    }

  list->rows_count = i;
  focus = d->focus[0] != '\0' ? filesapp_find(d, d->focus) : -1;
  if (focus >= 0 && focus < FILESAPP_ROWS)
    {
      in->focus = list->rows[focus].id;
    }
}

void filesapp_build_reading(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_FOLDER;
  filesapp_where(d, d->path, in->title, FILESAPP_TITLE_MAX + 1);
  in->which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
  strlcpy(in->content.busy.heading, _("Reading the card"),
          sizeof(in->content.busy.heading));
}

static void filesapp_item(FAR pnut_ui_show_request_t *in,
                          FAR const char *label, FAR const char *text)
{
  FAR pnut_ui_item_t *item =
    &in->content.detail.items[in->content.detail.items_count++];

  strlcpy(item->label, label, sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  filesapp_copy(item->value.text, text, sizeof(item->value.text));
}

void filesapp_build_details(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const struct files_detail_s *det = &d->subject_detail;
  char text[sizeof(((FAR pnut_ui_item_t *)0)->value.text)];

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_DETAILS;
  filesapp_short(d->subject, in->title);
  in->middle_off = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;

  filesapp_item(in, _("Kind"), d->subject_kind == FILES_DIR ?
                               _("Folder") : _("File"));
  if (det->ok && d->subject_kind != FILES_DIR)
    {
      files_size_text(det->size, filesapp_sep(), text, sizeof(text));
      filesapp_item(in, _("Size"), text);
    }

  if (det->ok)
    {
      filesapp_when(d, det->modified, text, sizeof(text));
      filesapp_item(in, _("Modified"), text);
    }

  filesapp_where(d, d->subject_dir, text, sizeof(text));
  filesapp_item(in, _("Where"), text);

  filesapp_option(in, FILESAPP_OPT_RENAME, _("Rename"), "r");
  filesapp_option(in, FILESAPP_OPT_DELETE, _("Delete"), "x");
}

/* A text file read (choice 2B): its name the title, its text in pages,
 * no primary action
 */

void filesapp_build_text(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_TEXT;
  filesapp_short(d->subject, in->title);
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in->content.editor.size = d->text_len;
  in->content.editor.read_only = true;
}

void filesapp_build_rename(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_form_row_t *row = &in->content.form.rows[0];

  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_RENAME;
  strlcpy(in->title, _("Rename"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in->content.form.rows_count = 1;
  in->focus = FILESAPP_NAME_ROW;

  row->id = FILESAPP_NAME_ROW;
  row->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
  strlcpy(row->label, _("Name"), sizeof(row->label));
  row->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  strlcpy(row->value.text, d->subject, sizeof(row->value.text));
}

void filesapp_build_confirm(FAR struct filesapp_s *d, uint32_t option,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = option;
  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  filesapp_copy(in->content.confirm.question, question,
                sizeof(in->content.confirm.question));
  filesapp_copy(in->content.confirm.detail, detail,
                sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, confirm,
          sizeof(in->content.confirm.confirm));
}

void filesapp_build_deleting(FAR struct filesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = 0;
  memset(in, 0, sizeof(*in));
  in->screen = FILESAPP_SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
  strlcpy(in->content.busy.heading, _("Deleting"),
          sizeof(in->content.busy.heading));
  filesapp_short(d->subject, in->content.busy.text);
  in->content.busy.cancel = true;
}
