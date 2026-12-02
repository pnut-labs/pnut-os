/****************************************************************************
 * pnut-os/src/system/power.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <string.h>
#include <unistd.h>

#include <pnut/log.h>
#include <pnut/loop.h>

#include "power.h"

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void power_board(FAR struct pnut_board_client_s *client,
                        bool connected, FAR void *arg);
static void power_restart(FAR struct pnut_power_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_power_restart_request_t *in,
                          FAR void *arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct pnut_power_handlers_s g_power_handlers =
{
  power_restart
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: power_end
 *
 * Description:
 *   End the device's run: power it off, or restart it.  The others first,
 *   each finishing in order; then this program.  Off only once this
 *   program stops for it: stopped meanwhile by NxInit, it starts again,
 *   and powers off (at a low battery) in order then.
 *
 ****************************************************************************/

static void power_end(FAR struct power_s *power, bool restart)
{
  FAR struct pnut_loop_s *loop = power->module.loop;
  int ret;

  if (power->timer != NULL)
    {
      pnut_timer_cancel(loop, power->timer);
      power->timer = NULL;
    }

  power->restart = restart;
  if (power->config.halt != NULL)
    {
      power->halting = true;
      ret = power->config.halt(power->config.halt_arg,
                               power->config.halt_wait, power);
      if (ret >= 0)
        {
          return;
        }

      power->halting = false;
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "Cannot stop the other programs: %d", ret);
    }

  power->off = true;
  pnut_loop_stop(loop, 0);
}

/****************************************************************************
 * Name: power_restart
 *
 * Description:
 *   Restart, from the system UI alone (a change of language, RFC 0037):
 *   answered first, then the device's run ends.  Asked again meanwhile,
 *   it is answered again; asked while powering off, it is not.
 *
 ****************************************************************************/

static void power_restart(FAR struct pnut_power_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_power_restart_request_t *in,
                          FAR void *arg)
{
  FAR struct power_s *power = arg;
  FAR const char *program;
  pnut_power_reply_t out;
  int ret;

  ret = power->config.who(power->config.identity, req->pid, &program);
  if (ret == -EAGAIN)
    {
      pnut_power_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0, NULL);
      return;
    }

  if (ret < 0 || strcmp(program, "ui") != 0)
    {
      pnut_power_fail(server, req, PNUT_STATUS_DENIED, 0, NULL);
      return;
    }

  if ((power->halting || power->off) && !power->restart)
    {
      pnut_power_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_power_restart_reply(server, req, PNUT_STATUS_OK, &out);
  if (power->halting || power->off)
    {
      return;
    }

  pnut_log(&power->module, PNUT_LOG_INFO, "Restarting, as asked");
  power_end(power, true);
}

/****************************************************************************
 * Name: power_close
 *
 * Description:
 *   Let go of the gauge and the charger: no more readings.
 *
 ****************************************************************************/

static void power_close(FAR struct power_s *power)
{
  if (power->gauge >= 0)
    {
      close(power->gauge);
      power->gauge = -1;
    }

  if (power->charger >= 0)
    {
      close(power->charger);
      power->charger = -1;
    }
}

/****************************************************************************
 * Name: power_read
 *
 * Description:
 *   One reading.  A voltage at or under the cutoff on battery power counts
 *   towards powering off; anything else starts the count again, so that a
 *   dip under a burst of current, a radio sending, does not.
 *
 ****************************************************************************/

static void power_publish(FAR struct power_s *power, int level,
                          bool charging)
{
  pnut_battery_info_t info;

  if (power->battery == NULL || level < 0)
    {
      return;
    }

  memset(&info, 0, sizeof(info));
  info.level    = level > 100 ? 100 : level;
  info.charging = charging;
  if (power->published && info.level == power->shown.level &&
      info.charging == power->shown.charging)
    {
      return;
    }

  if (pnut_battery_info_publish(power->battery, &info) >= 0)
    {
      power->shown     = info;
      power->published = true;
    }
}

static void power_read(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct power_s *power = arg;
  bool external = false;
  bool charging = false;
  int level = -1;
  int mv = 0;
  int ret;

  ret = power->config.measure(power->config.arg, power->gauge,
                              power->charger, &mv, &external, &level,
                              &charging);
  if (ret == -ENODEV)
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "The battery is gone: no more readings");
      pnut_timer_cancel(loop, power->timer);
      power->timer = NULL;
      power_close(power);
      return;
    }

  if (ret < 0)
    {
      if (!power->failing)
        {
          pnut_log(&power->module, PNUT_LOG_WARNING,
                   "Cannot read the battery: %d", ret);
          power->failing = true;
        }

      return;
    }

  power->failing = false;
  power_publish(power, level, charging);

  if (external || mv > power->config.cutoff)
    {
      power->low = 0;
      return;
    }

  power->low++;
  if (power->low < power->config.reads)
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "Battery at %d mV, at or under %d mV: %u of %u readings", mv,
               power->config.cutoff, power->low, power->config.reads);
      return;
    }

  pnut_log(&power->module, PNUT_LOG_ERROR,
           "Battery at %d mV, at or under %d mV: powering off", mv,
           power->config.cutoff);
  power_end(power, false);
}

/****************************************************************************
 * Name: power_rate
 *
 * Description:
 *   Time announced the sleep clock's rate: hand it to the kernel, which
 *   corrects the time each light sleep moves the clock on by (RFC 0028).
 *
 ****************************************************************************/

static void power_rate(FAR struct pnut_sleep_rate_reader_s *reader,
                       FAR const pnut_sleep_rate_t *msg, FAR void *arg)
{
  FAR struct power_s *power = arg;
  int ret;

  ret = power->config.sleep_rate(power->config.arg, msg->ppb);
  if (ret < 0)
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "The kernel took no sleep clock's rate (%+" PRId32
               " ppb): %d", msg->ppb, ret);
      return;
    }

  pnut_log(&power->module, PNUT_LOG_INFO,
           "Light sleeps corrected by %+" PRId32 " ppb, %s", msg->ppb,
           msg->learnt ? "learnt" : "the device's");
}

/****************************************************************************
 * Name: power_watch
 *
 * Description:
 *   Start reading the battery, once the cutoff and the gauge's and the
 *   charger's device files are known; NULL for none.  Whether the readings
 *   started.
 *
 ****************************************************************************/

static bool power_watch(FAR struct power_s *power,
                        FAR struct pnut_loop_s *loop,
                        FAR const char *gauge, FAR const char *charger)
{
  bool external = false;
  bool charging = false;
  int level = -1;
  int mv = 0;
  int ret;

  if (power->config.cutoff <= 0)
    {
      return false;
    }

  if (gauge == NULL)
    {
      pnut_log(&power->module, PNUT_LOG_INFO,
               "No gauge for the battery: no power-off at a low battery");
      return false;
    }

  power->gauge = open(gauge, O_RDONLY | O_CLOEXEC);
  if (power->gauge < 0)
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "Cannot open the battery's gauge, %s: %d; no power-off at a "
               "low battery", gauge, -errno);
      return false;
    }

  if (charger != NULL)
    {
      power->charger = open(charger, O_RDONLY | O_CLOEXEC);
      if (power->charger < 0)
        {
          pnut_log(&power->module, PNUT_LOG_WARNING,
                   "Cannot open the charger, %s: %d; the gauge tells of "
                   "external power", charger, -errno);
        }
    }

  ret = power->config.measure(power->config.arg, power->gauge,
                              power->charger, &mv, &external, &level,
                              &charging);
  if (ret == -ENODEV)
    {
      pnut_log(&power->module, PNUT_LOG_INFO,
               "No battery: no power-off at a low battery");
      power_close(power);
      return false;
    }

  if (ret >= 0)
    {
      power_publish(power, level, charging);
    }

  ret = pnut_timer_start(loop, power->config.interval,
                         power->config.interval, power_read, power,
                         &power->timer);
  if (ret < 0)
    {
      /* The program serves the others all the same */

      pnut_log(&power->module, PNUT_LOG_ERROR,
               "No timer for the battery: %d; no power-off at a low "
               "battery", ret);
      power->timer = NULL;
      power_close(power);
      return false;
    }

  return true;
}

/****************************************************************************
 * Name: power_part
 *
 * Description:
 *   The description's first part of a kind, with that detail unless it is
 *   zero, or NULL.
 *
 ****************************************************************************/

static FAR const pnut_board_part_t *
power_part(FAR const pnut_board_description_t *description,
           pnut_board_part_kind_t kind, pb_size_t detail)
{
  pb_size_t i;

  for (i = 0; i < description->parts_count; i++)
    {
      if (description->parts[i].kind == kind &&
          (detail == 0 || description->parts[i].which_detail == detail))
        {
          return &description->parts[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: power_described
 *
 * Description:
 *   Board's description came: the battery's power-off voltage is the
 *   cutoff, and the battery's and the charger's device files are the
 *   gauge and the charger.  Board is asked once: the description does not
 *   change while the device runs.
 *
 ****************************************************************************/

static void power_described(FAR struct pnut_board_client_s *client,
                            int status,
                            FAR const pnut_board_description_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct power_s *power = arg;
  FAR const pnut_board_part_t *battery;
  FAR const pnut_board_part_t *charger;

  /* No answer: the connection was lost, and the library connects again,
   * when Board is asked again; or Board did not answer in time
   */

  if (status == PNUT_STATUS_TIMEOUT ||
      (status == PNUT_STATUS_UNAVAILABLE && err == NULL))
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "No answer from Board: status %d; asking again", status);
      if (status == PNUT_STATUS_TIMEOUT)
        {
          power_board(client, true, power);
        }

      return;
    }

  pnut_board_disconnect(&power->board);
  power->board_open = false;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      /* A target without a description is told so; anything else is
       * unexpected
       */

      pnut_log(&power->module, status == PNUT_STATUS_UNAVAILABLE ?
               PNUT_LOG_INFO : PNUT_LOG_WARNING,
               "No description from Board: status %d; no power-off at a "
               "low battery", status);
      return;
    }

  battery = power_part(out, PNUT_BOARD_PART_KIND_BATTERY,
                       PNUT_BOARD_PART_BATTERY_TAG);
  if (battery == NULL || battery->detail.battery.empty_mv == 0)
    {
      pnut_log(&power->module, PNUT_LOG_INFO,
               "The description gives no power-off voltage for the "
               "battery: no power-off at a low battery");
      return;
    }

  charger = power_part(out, PNUT_BOARD_PART_KIND_CHARGER, 0);

  power->config.cutoff = battery->detail.battery.empty_mv;
  if (power_watch(power, power->module.loop,
                  battery->device[0] != '\0' ? battery->device : NULL,
                  charger != NULL && charger->device[0] != '\0' ?
                  charger->device : NULL))
    {
      pnut_log(&power->module, PNUT_LOG_INFO,
               "Powers off at or under %d mV, the battery's",
               power->config.cutoff);
    }
}

/****************************************************************************
 * Name: power_board
 ****************************************************************************/

static void power_board(FAR struct pnut_board_client_s *client,
                        bool connected, FAR void *arg)
{
  FAR struct power_s *power = arg;
  pnut_board_describe_request_t req;
  int ret;

  if (!connected)
    {
      return;
    }

  memset(&req, 0, sizeof(req));
  ret = pnut_board_describe(client, &req, 0, power_described, power);
  if (ret < 0)
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "Cannot ask Board: %d; no power-off at a low battery", ret);
    }
}

/****************************************************************************
 * Name: power_start
 ****************************************************************************/

static int power_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct power_s *power = (FAR struct power_s *)module;
  int ret;

  /* Restart only where the device can, and not without its interface:
   * the battery's guard goes on either way
   */

  if (power->config.restart && power->config.who != NULL)
    {
      ret = pnut_power_serve(loop, POWER_SERVICE, 0, &g_power_handlers,
                             power, &power->server);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING,
                   "Cannot serve: %d; no restart", ret);
        }
      else
        {
          power->serving = true;
        }
    }

  pnut_module_ready(module);

  ret = pnut_battery_info_advertise(loop, &power->battery);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING,
               "No battery topic: %d; the battery goes unshown", ret);
      power->battery = NULL;
    }

  if (power->config.sleep_rate != NULL)
    {
      ret = pnut_sleep_rate_subscribe(loop, power_rate, power,
                                      &power->rates);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING,
                   "No sleep_rate topic: %d; light sleeps go uncorrected",
                   ret);
        }
      else
        {
          power->rates_open = true;
        }
    }

  if (power->config.measure == NULL)
    {
      return OK;
    }

  if (power->config.board == NULL)
    {
      power_watch(power, loop, power->config.gauge, power->config.charger);
      return OK;
    }

  /* The cutoff and the devices are the description's */

  power->config.cutoff = 0;
  ret = pnut_board_connect(loop, power->config.board, power_board, power,
                           &power->board);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING,
               "No Board: %d; no power-off at a low battery", ret);
      return OK;
    }

  power->board_open = true;
  return OK;
}

/****************************************************************************
 * Name: power_stop
 ****************************************************************************/

static void power_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct power_s *power = (FAR struct power_s *)module;

  if (power->board_open)
    {
      pnut_board_disconnect(&power->board);
      power->board_open = false;
    }

  if (power->timer != NULL)
    {
      pnut_timer_cancel(loop, power->timer);
      power->timer = NULL;
    }

  if (power->rates_open)
    {
      pnut_sleep_rate_unsubscribe(&power->rates);
      power->rates_open = false;
    }

  if (power->battery != NULL)
    {
      pnut_topic_unadvertise(power->battery);
      power->battery = NULL;
    }

  if (power->serving)
    {
      pnut_power_close(&power->server);
      power->serving = false;
    }

  power_close(power);
  power->low       = 0;
  power->failing   = false;
  power->published = false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: power_init
 ****************************************************************************/

void power_init(FAR struct power_s *power,
                FAR const struct power_config_s *config)
{
  memset(power, 0, sizeof(*power));
  power->config        = *config;
  power->module.name   = "power";
  power->module.start  = power_start;
  power->module.stop   = power_stop;
  power->gauge         = -1;
  power->charger       = -1;

  if (power->config.reads == 0)
    {
      power->config.reads = 1;
    }
}

/****************************************************************************
 * Name: power_wants_off
 ****************************************************************************/

bool power_wants_off(FAR const struct power_s *power)
{
  return power->off && !power->restart;
}

/****************************************************************************
 * Name: power_wants_restart
 ****************************************************************************/

bool power_wants_restart(FAR const struct power_s *power)
{
  return power->off && power->restart;
}

/****************************************************************************
 * Name: power_halted
 ****************************************************************************/

void power_halted(FAR struct power_s *power, int running)
{
  if (!power->halting)
    {
      return;
    }

  power->halting = false;
  if (running > 0)
    {
      pnut_log(&power->module, PNUT_LOG_WARNING,
               "%d programs still run: %s", running,
               power->restart ? "restarting" : "powering off");
    }

  power->off = true;
  pnut_loop_stop(power->module.loop, 0);
}
