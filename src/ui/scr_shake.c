/****************************************************************************
 * pnut-os/src/ui/scr_shake.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The screen that asks the owner to shake the phone before a key that has
 * to last is made (RFC 0039, What the owner sees; RFC 0037, A shake for a
 * key): a page of the system UI's own asks for it, or an app (host.c).  The
 * movement is for the system's random numbers (motion.proto, Shake); Motion
 * only says how much there was, on its Shake stream.  The bar is drawn again
 * once, at half; at the end a short buzz, since nobody reads while shaking,
 * and the page or the app beneath shows what was made.  Back is Cancel.
 * While the phone moves, touches and Enter do nothing: a thumb on the glass
 * would choose something, on the page beneath too, until the glass shows
 * that.  Skip comes after ten seconds in a row without movement, and goes at
 * the next one: ten seconds anew.
 *
 * Motion is asked first: on a device that has no motion sensor, or a broken
 * one, nothing is shown.  Nor where NuttX mixes no movement into its random
 * numbers (ui_config_s, shake): the screen would claim a help there is not,
 * and Motion is not asked.  Any other refusal, and a stream that ends, is
 * asked again, the movement so far kept here: at once where only Motion's
 * time for one shake is over.  Under another screen (a call, the SIM PIN,
 * the notification centre) the stream is given up, so that Motion serves
 * the others, and asked for again after.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "apptpl.h"
#include "blocks.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SHAKE_MOTION      "motion"
#define SHAKE_HAPTICS     "haptics"

/* The movement asked for (RFC 0039: about 5 s in all; a guess, to be tried
 * on the device), and when the bar is drawn again
 */

#define SHAKE_ENOUGH_MS   5000
#define SHAKE_HALF_MS     (SHAKE_ENOUGH_MS / 2)

/* Motion's answer is waited for so long, inside the window of the key that
 * asked (redraw.h), then the screen comes without it; Motion not reached at
 * all by then is waited for longer, and is no motion sensor after that
 */

#define SHAKE_WAIT_MS     400
#define SHAKE_REACH_MS    2000

#define SHAKE_CALL_MS     5000    /* A Shake's answer; Motion may take 2 s */
#define SHAKE_AGAIN_MS    500     /* Refused, or failed: asked again */
#define SHAKE_BUZZ_MS     1000    /* Haptics' answer */

/* Motion says something four times a second: silent so long, the phone is
 * taken as still.  The items it may send before more credit is given.
 */

#define SHAKE_SILENT_MS   1000
#define SHAKE_CREDIT      4

/* Idea A's geometry: the picture 12 px under the header and in from the
 * side, 10 px between the parts, which are a Busy's (tpl_busy.c)
 */

#define SHAKE_PAD         12

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What the screen says of a key: the header's icon and title, and why */

struct shake_for_s
{
  FAR const char *icon;
  FAR const char *title;
  FAR const char *why;
};

struct shake_scr_s
{
  struct tpl_busy_s busy;         /* First: the tests read it */
  FAR lv_obj_t *why;
  FAR lv_obj_t *keys;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void shake_ask(FAR struct ui_shake_s *sh);

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* By UiShakeFor; the texts translated where they are drawn */

static const struct shake_for_s g_shake_for[] =
{
  { NULL, NULL, NULL },
  { UI_ICON_LORA, UI_T_SHAKE_IDENTITY, UI_T_SHAKE_WHY_IDENTITY },
  { UI_ICON_PASSWORDS, UI_T_SHAKE_KEY, UI_T_SHAKE_WHY_KEY },
  { UI_ICON_PASSWORDS, UI_T_SHAKE_PASSWORD, UI_T_SHAKE_WHY_PASSWORD }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t shake_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void shake_cancel_timer(FAR struct ui_shake_s *sh,
                               FAR struct pnut_timer_s **timer)
{
  if (*timer != NULL)
    {
      pnut_timer_cancel(sh->ui->module.loop, *timer);
      *timer = NULL;
    }
}

/* Haptics let go of: once nothing is under way, and its buzz was answered */

static void shake_haptics_off(FAR struct ui_shake_s *sh)
{
  if (sh->haptics_open && !sh->buzzing && sh->state == UI_SHAKE_NONE)
    {
      pnut_haptics_disconnect(&sh->haptics);
      sh->haptics_open = false;
    }
}

static void shake_buzzed(FAR struct pnut_haptics_client_s *client,
                         int status, FAR const pnut_haptics_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&sh->ui->module, PNUT_LOG_INFO, "The shake: no buzz: %d",
               status);
    }

  sh->buzzing = false;
  shake_haptics_off(sh);
}

/* The short buzz that tells the owner to stop: an outcome, and not one of
 * the interface's ticks, which are off on a device with a keyboard
 */

static void shake_buzz(FAR struct ui_shake_s *sh)
{
  pnut_haptics_effect_request_t in;

  memset(&in, 0, sizeof(in));
  in.effect   = PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_SUCCESS;
  in.use      = PNUT_HAPTICS_USE_HAPTICS_USE_NOTIFICATION;
  sh->buzzing = sh->haptics_open &&
                pnut_haptics_effect(&sh->haptics, &in, SHAKE_BUZZ_MS,
                                    shake_buzzed, sh) >= 0;
}

/* The shake is over: Motion let go of, whoever asked for it told.  The
 * screen is still there.
 */

static void shake_over(FAR struct ui_shake_s *sh, uint8_t end)
{
  scr_shaken_t told = sh->told;

  if (sh->state == UI_SHAKE_NONE)
    {
      return;
    }

  sh->state = UI_SHAKE_NONE;
  sh->told  = NULL;
  sh->top   = false;
  sh->asked = false;
  sh->on    = false;
  sh->connected = false;
  shake_cancel_timer(sh, &sh->wait);
  shake_cancel_timer(sh, &sh->again);
  shake_cancel_timer(sh, &sh->quiet_timer);
  pnut_motion_disconnect(&sh->motion);
  shake_haptics_off(sh);
  if (told != NULL)
    {
      told(sh->ui, sh->arg, false, end);
    }
}

/* ... and its screen off: after the word, so that an app has it before it
 * is asked for its screen (Shown).  Gone by itself, not by a key, the hand
 * is still shaking: the screen beneath takes nothing until the glass shows
 * it.
 */

static void shake_end(FAR struct ui_shake_s *sh, uint8_t end)
{
  FAR struct ui_s *ui = sh->ui;
  FAR struct screen_s *s;
  uint32_t serial = sh->serial;

  shake_over(sh, end);
  s = ui_find(ui, serial);
  if (s != NULL)
    {
      if (end == PNUT_UI_SHAKE_END_UI_SHAKE_DONE ||
          end == PNUT_UI_SHAKE_END_UI_SHAKE_NOT_SHOWN)
        {
          ui->armed = UI_ARMED_UNDRAWN;
        }

      ui_remove(ui, s);
      ui_place(ui);
      ui_ask_waiting(ui);         /* A question that waited for it */
    }
}

/* The bar, the line under it and the softkeys, as the shake stands.  Past
 * half the line says so to the end, with Skip there or not.
 */

static void shake_draw(FAR struct ui_shake_s *sh)
{
  FAR struct screen_s *s = ui_find(sh->ui, sh->serial);
  FAR struct shake_scr_s *st;
  int i;

  if (s == NULL)
    {
      return;
    }

  st = s->state;
  for (i = 0; i < TPL_BUSY_STEPS; i++)
    {
      lv_obj_set_style_bg_opa(st->busy.steps[i],
                              sh->half && i < TPL_BUSY_STEPS / 2 ?
                              LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }

  block_set_text(st->busy.text, sh->half ? UI_T_SHAKE_HALF :
                                sh->skip ? UI_T_SHAKE_STILL :
                                           UI_T_SHAKE_ASKS);
  if (st->keys != NULL)
    {
      lv_obj_delete(st->keys);
    }

  st->keys = block_softkeys(s->root, "", sh->skip ? UI_T_SHAKE_SKIP : "",
                            UI_T_CANCEL);
  ui_place(sh->ui);
}

/* Ten seconds without movement: Skip, unless it moved meanwhile */

static void shake_quiet(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg);

static void shake_quiet_start(FAR struct ui_shake_s *sh)
{
  uint32_t ms = sh->ui->config.still != 0 ? sh->ui->config.still :
                                            UI_SHAKE_STILL_MS;
  uint64_t past = shake_ms() - sh->quiet;

  if (sh->quiet_timer == NULL && !sh->skip &&
      pnut_timer_start(sh->ui->module.loop,
                       past < ms ? (uint32_t)(ms - past) : 0, 0,
                       shake_quiet, sh, &sh->quiet_timer) < 0)
    {
      sh->quiet_timer = NULL;     /* No timer: Back leaves all the same */
    }
}

static void shake_quiet(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;
  uint32_t ms = sh->ui->config.still != 0 ? sh->ui->config.still :
                                            UI_SHAKE_STILL_MS;

  sh->quiet_timer = NULL;
  if (shake_ms() - sh->quiet < ms)
    {
      shake_quiet_start(sh);
      return;
    }

  sh->skip  = true;
  sh->armed = UI_ARMED_UNDRAWN;
  shake_draw(sh);
}

/* Whether the phone moves, as far as is known: from Motion's last word, and
 * until its first one
 */

static bool shake_moving(FAR const struct ui_shake_s *sh)
{
  return sh->moving && shake_ms() - sh->heard < SHAKE_SILENT_MS;
}

static void shake_again(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  sh->again = NULL;
  shake_ask(sh);
}

static void shake_ask_later(FAR struct ui_shake_s *sh)
{
  if (sh->again == NULL &&
      pnut_timer_start(sh->ui->module.loop, SHAKE_AGAIN_MS, 0, shake_again,
                       sh, &sh->again) < 0)
    {
      sh->again = NULL;
    }
}

/* The stream is over, whoever ended it: what moved in it is kept */

static void shake_stream_over(FAR struct ui_shake_s *sh)
{
  sh->asked   = false;
  sh->on      = false;
  sh->before += sh->moved;
  sh->moved   = 0;
}

/* Motion let go of while the screen is under another: no app is kept from
 * the movement meanwhile
 */

static void shake_let_go(FAR struct ui_shake_s *sh)
{
  if (sh->asked || sh->on)
    {
      pnut_motion_shake_cancel(&sh->motion, sh->stream);
      shake_stream_over(sh);
    }

  shake_cancel_timer(sh, &sh->again);
  shake_cancel_timer(sh, &sh->quiet_timer);
}

/* Motion's word, four times a second: the movement in this stream so far */

static void shake_item(FAR struct pnut_motion_client_s *client, int status,
                       FAR const pnut_motion_shaking_t *item, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;
  bool more = false;
  uint32_t moved;

  if (status != PNUT_STATUS_OK || item == NULL)
    {
      pnut_log(&sh->ui->module, PNUT_LOG_INFO,
               "The shake: Motion's stream ended: %d", status);
      shake_stream_over(sh);

      /* ENDED, only its time was over: at once, as the apps hear of the
       * movement in between; but a Motion that ends each stream as it opens
       * is not asked without a pause
       */

      if (status == PNUT_STATUS_ENDED &&
          shake_ms() - sh->last >= SHAKE_AGAIN_MS)
        {
          shake_ask(sh);
        }
      else
        {
          shake_ask_later(sh);
        }

      return;
    }

  sh->owed++;
  if (pnut_motion_shake_credit(client, sh->stream, sh->owed) >= 0)
    {
      sh->owed = 0;
    }

  /* Neither, in a new stream's first words: what was known holds on */

  sh->heard = shake_ms();
  if (item->still_ms != 0 || item->moved_ms != 0)
    {
      sh->moving = item->still_ms == 0;
    }

  if (item->moved_ms > sh->moved)
    {
      more      = true;
      sh->moved = item->moved_ms;
      sh->quiet = sh->heard;

      /* A thumb down as it moves is on the glass by chance: lifted later,
       * once the phone is still, it is no tap
       */

      if (sh->ui->config.input != NULL)
        {
          input_forget(sh->ui->config.input);
        }
    }

  moved = sh->before + sh->moved;
  if (moved >= SHAKE_ENOUGH_MS)
    {
      shake_buzz(sh);
      shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_DONE);
    }
  else if ((moved >= SHAKE_HALF_MS && !sh->half) || (more && sh->skip))
    {
      sh->half = moved >= SHAKE_HALF_MS;
      sh->skip = false;
      shake_draw(sh);
      shake_quiet_start(sh);
    }
}

/* Where the screen goes: over the page that asked, or the app's own screen,
 * and under what came over that meanwhile; -1 when it went
 */

static int shake_place(FAR const struct ui_shake_s *sh)
{
  FAR struct ui_s *ui = sh->ui;
  int i;

  for (i = ui->depth - 1; i >= 0; i--)
    {
      if (sh->over != 0 ? ui->stack[i]->serial == sh->over :
                          ui->stack[i]->cls == &g_scr_app)
        {
          return i + 1;
        }
    }

  return -1;
}

/* Its screen came under another (a call's), and its time to be seen is
 * over.  CANCELLED: whoever asked was told that it comes, and the other ends
 * would have the key made, which the owner was never asked about.
 */

static void shake_unseen(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  sh->wait = NULL;
  pnut_log(&sh->ui->module, PNUT_LOG_INFO, "The shake: not seen in time");
  shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
}

/* The screen comes, once, and whoever asked is told so */

static void shake_show(FAR struct ui_shake_s *sh)
{
  int index = shake_place(sh);
  uint64_t now;
  int ret;

  shake_cancel_timer(sh, &sh->wait);
  if (index < 0)
    {
      shake_over(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
      return;
    }

  sh->state = UI_SHAKE_UP;
  if (sh->told != NULL)
    {
      sh->told(sh->ui, sh->arg, true, 0);
    }

  if (sh->state != UI_SHAKE_UP)
    {
      return;                     /* The app went as it was told */
    }

  ret = ui_insert(sh->ui, index, &g_scr_shake, sh);
  if (ret < 0)
    {
      pnut_log(&sh->ui->module, PNUT_LOG_ERROR, "No shake's screen: %d",
               ret);
      shake_over(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
    }
  else if (!sh->top)
    {
      shake_let_go(sh);           /* It came under a call's, or the like */
      now = shake_ms();
      if (sh->until != 0 &&
          pnut_timer_start(sh->ui->module.loop,
                           sh->until > now ? (uint32_t)(sh->until - now) : 0,
                           0, shake_unseen, sh, &sh->wait) < 0)
        {
          shake_unseen(sh->ui->module.loop, NULL, sh);
        }
    }
}

/* Motion answered.  Not able: there is no shake on this device, now.
 * Anything else is asked again: Motion starts, cannot be told who calls, or
 * has another caller.
 */

static void shake_opened(FAR struct pnut_motion_client_s *client, int status,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  sh->asked = false;
  if (status == PNUT_STATUS_DENIED ||
      (err != NULL && err->code == PNUT_MOTION_ERROR_CODE_NOT_ABLE))
    {
      pnut_log(&sh->ui->module, status == PNUT_STATUS_DENIED ?
               PNUT_LOG_ERROR : PNUT_LOG_INFO,
               "The shake: none on this device: %d", status);
      shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_NOT_SHOWN);
      return;
    }

  if (status == PNUT_STATUS_OK)
    {
      sh->on    = true;
      sh->moved = 0;
      sh->owed  = 0;
    }
  else
    {
      pnut_log(&sh->ui->module, PNUT_LOG_INFO,
               "The shake: Motion not now: %d", status);
      shake_ask_later(sh);
    }

  if (sh->state == UI_SHAKE_ASKING)
    {
      shake_show(sh);
    }
}

/* Ask Motion, unless it was, will be in a moment, or the screen is under
 * another
 */

static void shake_ask(FAR struct ui_shake_s *sh)
{
  pnut_motion_shake_request_t in;

  if (!sh->connected || sh->asked || sh->on || sh->again != NULL ||
      (sh->state == UI_SHAKE_UP && !sh->top))
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  sh->last  = shake_ms();
  sh->asked = pnut_motion_shake(&sh->motion, &in, SHAKE_CREDIT,
                                SHAKE_CALL_MS, shake_opened, shake_item, sh,
                                &sh->stream) >= 0;
  if (!sh->asked)
    {
      shake_ask_later(sh);
    }
}

static void shake_motion_state(FAR struct pnut_motion_client_s *client,
                               bool connected, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  sh->connected = connected;
  if (connected)
    {
      shake_ask(sh);
    }
}

/* No answer from Motion yet: it is there, and the screen need not wait; or
 * it cannot be reached
 */

static void shake_waited(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  sh->wait = NULL;
  if (sh->connected)
    {
      shake_show(sh);
    }
  else if (sh->waited ||
           pnut_timer_start(loop, SHAKE_REACH_MS - SHAKE_WAIT_MS, 0,
                            shake_waited, sh, &sh->wait) < 0)
    {
      sh->wait = NULL;
      pnut_log(&sh->ui->module, PNUT_LOG_WARNING,
               "The shake: Motion not reached");
      shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_NOT_SHOWN);
    }

  sh->waited = true;
}

/* No shake in this build (ui_config_s, shake): the word, from the loop */

static void shake_none(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct ui_shake_s *sh = arg;

  sh->wait = NULL;
  pnut_log(&sh->ui->module, PNUT_LOG_INFO, "The shake: not in this build");
  shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_NOT_SHOWN);
}

static void shake_build(FAR struct screen_s *s)
{
  FAR struct ui_shake_s *sh = &s->ui->shake;
  FAR struct shake_scr_s *st = s->state;
  FAR const struct shake_for_s *f = &g_shake_for[sh->key];
  pnut_ui_busy_t busy;
  FAR lv_obj_t *box;
  FAR lv_obj_t *icon;

  sh->serial = s->serial;
  ui_header(s, f->icon, _(f->title));

  /* The picture and a Busy's parts, why the phone is shaken among them,
   * from the top down: a change of the last line moves nothing
   */

  box = lv_obj_create(s->root);
  theme_box(box);
  lv_obj_set_pos(box, 0, BLOCK_HEADER_H);
  lv_obj_set_size(box, 240, 320 - BLOCK_HEADER_H - BLOCK_FOOTER_H);
  lv_obj_set_style_pad_hor(box, SHAKE_PAD, 0);
  lv_obj_set_style_pad_top(box, SHAKE_PAD, 0);
  lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);

  icon = lv_label_create(box);
  theme_label(icon, &g_ui_icons_44);
  lv_label_set_text(icon, UI_ICON_SHAKE);

  memset(&busy, 0, sizeof(busy));
  busy.has_progress = true;
  tpl_busy_parts(s, &st->busy, box, &busy);
  block_set_text(st->busy.heading, UI_T_SHAKE_HEAD);

  st->why = lv_label_create(box);
  theme_label(st->why, &g_ui_text);
  lv_label_set_long_mode(st->why, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(st->why, lv_pct(100));
  lv_label_set_text(st->why, _(f->why));
  lv_obj_move_to_index(st->why, lv_obj_get_index(st->busy.bar));
  shake_draw(sh);
}

/* Back cancels at any time.  While the phone moves nothing else is taken,
 * the right softkey neither, which is a touch.  Enter is Skip, once that is
 * on the glass.
 */

static bool shake_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct ui_shake_s *sh = &s->ui->shake;

  if (action != UI_ACT_BACK && shake_moving(sh))
    {
      return true;
    }

  switch (action)
    {
      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:

        /* Back held on is no key for the screen beneath: an app would take
         * its repeats for new presses, and may ask for a shake with each
         */

        if (sh->ui->config.input != NULL)
          {
            input_forget(sh->ui->config.input);
          }

        shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
        break;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        if (sh->skip && shake_ms() >= sh->armed)
          {
            shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_SKIPPED);
          }

        break;

      default:
        break;
    }

  return true;
}

/* Taken off by another hand than its own (Home, the page beneath it gone):
 * cancelled
 */

static void shake_leave(FAR struct screen_s *s)
{
  FAR struct ui_shake_s *sh = &s->ui->shake;

  if (sh->state == UI_SHAKE_UP && sh->serial == s->serial)
    {
      shake_over(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
    }
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_shake =
{
  "shake",
  shake_build,
  shake_key,
  NULL,
  NULL,
  shake_leave,
  sizeof(struct shake_scr_s)
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

bool scr_shake_known(int key)
{
  return key > 0 &&
         key < (int)(sizeof(g_shake_for) / sizeof(g_shake_for[0]));
}

int scr_shake(FAR struct ui_s *ui, int key, uint32_t over, uint64_t until,
              scr_shaken_t told, FAR void *arg)
{
  FAR struct ui_shake_s *sh = &ui->shake;
  int ret;

  if (!scr_shake_known(key))
    {
      return -EINVAL;
    }

  if (sh->state != UI_SHAKE_NONE)
    {
      return -EBUSY;
    }

  sh->ui     = ui;
  sh->key    = key;
  sh->over   = over;
  sh->until  = until;
  sh->serial = 0;
  sh->told   = told;
  sh->arg    = arg;
  sh->top    = false;
  sh->half   = false;
  sh->skip   = false;
  sh->waited = false;
  sh->before = 0;
  sh->moved  = 0;
  if (!ui->config.shake)
    {
      ret = pnut_timer_start(ui->module.loop, 0, 0, shake_none, sh,
                             &sh->wait);
      if (ret < 0)
        {
          sh->wait = NULL;
          return ret;
        }

      sh->state = UI_SHAKE_ASKING;
      return 0;
    }

  ret = pnut_motion_connect(ui->module.loop, SHAKE_MOTION,
                            shake_motion_state, sh, &sh->motion);
  if (ret < 0)
    {
      return ret;
    }

  sh->state = UI_SHAKE_ASKING;
  if (!sh->haptics_open)
    {
      sh->haptics_open = pnut_haptics_connect(ui->module.loop,
                                              SHAKE_HAPTICS, NULL, NULL,
                                              &sh->haptics) >= 0;
    }

  ret = pnut_timer_start(ui->module.loop, SHAKE_WAIT_MS, 0, shake_waited,
                         sh, &sh->wait);
  if (ret < 0)
    {
      sh->wait = NULL;
      sh->told = NULL;
      shake_over(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
      return ret;
    }

  return 0;
}

void scr_shake_gone(FAR struct ui_s *ui, FAR const void *arg, bool tell)
{
  FAR struct ui_shake_s *sh = &ui->shake;

  if (sh->state != UI_SHAKE_NONE && sh->arg == arg)
    {
      if (!tell)
        {
          sh->told = NULL;
        }

      shake_end(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
    }
}

bool scr_shake_shown(FAR struct ui_s *ui)
{
  FAR struct screen_s *s = ui_top(ui);

  return s != NULL && s->cls == &g_scr_shake;
}

bool scr_shake_moving(FAR struct ui_s *ui)
{
  return ui->shake.top && shake_moving(&ui->shake);
}

void scr_shake_top(FAR struct ui_s *ui)
{
  FAR struct ui_shake_s *sh = &ui->shake;
  bool top = scr_shake_shown(ui);

  if (sh->state != UI_SHAKE_UP || top == sh->top)
    {
      return;
    }

  sh->top = top;
  if (!top)
    {
      shake_let_go(sh);
      return;
    }

  /* Seen, for the first time or again: ten seconds from now, unless Skip
   * is there already, and taken as moving until Motion says otherwise
   */

  shake_cancel_timer(sh, &sh->wait);    /* Seen in time */
  sh->moving = true;
  sh->heard  = shake_ms();
  sh->quiet  = sh->heard;
  shake_quiet_start(sh);
  shake_ask(sh);
}

void scr_shake_stop(FAR struct ui_s *ui)
{
  FAR struct ui_shake_s *sh = &ui->shake;

  sh->told    = NULL;
  sh->buzzing = false;
  shake_over(sh, PNUT_UI_SHAKE_END_UI_SHAKE_CANCELLED);
  if (sh->haptics_open)
    {
      pnut_haptics_disconnect(&sh->haptics);
      sh->haptics_open = false;
    }
}
