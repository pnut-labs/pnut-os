/****************************************************************************
 * pnut-os/src/mesh/mesh_radio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The owner's choice for the LoRa radio, and what Radio says of it
 * (mesh_radio.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <inttypes.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "mesh_radio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RADIO_OWNER     "radio"
#define RADIO_UNSET     "unset"

/* The settings read */

#define RADIO_CHOICE    0
#define RADIO_REGION    1
#define RADIO_SETTINGS  2
#define RADIO_ALL       ((1 << RADIO_SETTINGS) - 1)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const char *const g_radio_keys[RADIO_SETTINGS] =
{
  [RADIO_CHOICE] = "lora.app",
  [RADIO_REGION] = "region"
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void radio_read(FAR struct mesh_radio_s *radio);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: radio_changed
 ****************************************************************************/

static void radio_changed(FAR struct mesh_radio_s *radio)
{
  radio->config.changed(radio->config.arg);
}

/****************************************************************************
 * Name: radio_unregion
 *
 * Description:
 *   No region is in use, if both the topic and the setting say so.
 *
 * Returned Value:
 *   Whether something changed.
 *
 ****************************************************************************/

static bool radio_unregion(FAR struct mesh_radio_s *radio)
{
  bool changed = false;

  if (radio->unsaid && radio->no_region)
    {
      changed       = !radio->known || radio->region;
      radio->region = false;
      radio->known  = true;
    }

  return changed;
}

/****************************************************************************
 * Name: radio_wait
 *
 * Description:
 *   Read what is pending later, and later still the next time.
 *
 ****************************************************************************/

static void radio_again(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_radio_s *radio = arg;

  radio->timer = NULL;
  radio_read(radio);
}

static void radio_wait(FAR struct mesh_radio_s *radio)
{
  int ret;

  if (radio->timer != NULL)
    {
      return;
    }

  ret = pnut_timer_start(radio->module->loop, radio->wait, 0, radio_again,
                         radio, &radio->timer);
  if (ret < 0)
    {
      radio->timer = NULL;
      pnut_log(radio->module, PNUT_LOG_ERROR,
               "No timer to ask Settings of the radio again: %d", ret);
    }

  radio->wait = radio->wait < MESH_RADIO_WAIT_MAX / 2 ? 2 * radio->wait :
                                                        MESH_RADIO_WAIT_MAX;
}

/****************************************************************************
 * Name: radio_read_now
 *
 * Description:
 *   Settings changed, or Settings is there again: read them without waiting
 *   for the next try.
 *
 ****************************************************************************/

static void radio_read_now(FAR struct mesh_radio_s *radio, uint8_t which)
{
  radio->pending |= which;
  radio->wait     = radio->config.retry;
  if (radio->timer != NULL)
    {
      pnut_timer_cancel(radio->module->loop, radio->timer);
      radio->timer = NULL;
    }

  radio_read(radio);
}

/****************************************************************************
 * Name: radio_take
 *
 * Description:
 *   A setting's value.
 *
 * Returned Value:
 *   Whether something to read changed.
 *
 ****************************************************************************/

static bool radio_take(FAR struct mesh_radio_s *radio, uint8_t which,
                       FAR const char *value)
{
  if (which == RADIO_REGION)
    {
      radio->no_region = value[0] == '\0' ||
                         strcmp(value, RADIO_UNSET) == 0;
      return radio_unregion(radio);
    }

  if (radio->chosen && strcmp(radio->choice, value) == 0)
    {
      return false;
    }

  radio->chosen = true;
  strlcpy(radio->choice, value, sizeof(radio->choice));
  pnut_log(radio->module, PNUT_LOG_INFO, "The owner's choice for LoRa: %s",
           value[0] != '\0' ? value : "none");
  return true;
}

/****************************************************************************
 * Name: radio_got, radio_read
 *
 * Description:
 *   The settings that are pending, read one after another.  Any answer
 *   without a value is none: Radio may not have told Settings of its
 *   settings yet, and what was known stays.
 *
 ****************************************************************************/

static void radio_got(FAR struct pnut_settings_client_s *client, int status,
                      FAR const pnut_setting_value_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_radio_s *radio = arg;
  uint8_t which = radio->current;
  bool changed = false;

  radio->reading = false;
  if (status == PNUT_STATUS_OK && out != NULL &&
      out->which_value == PNUT_SETTING_VALUE_TEXT_TAG)
    {
      radio->wait = radio->config.retry;
      changed     = radio_take(radio, which, out->value.text);
      radio_read(radio);
    }
  else
    {
      pnut_log(radio->module, PNUT_LOG_DEBUG,
               "The setting " RADIO_OWNER ".%s is not known: status %d, "
               "code %" PRIu32, g_radio_keys[which], status,
               err != NULL ? err->code : 0);
      radio->pending |= 1 << which;
      radio_wait(radio);
    }

  if (changed)
    {
      radio_changed(radio);
    }
}

static void radio_read(FAR struct mesh_radio_s *radio)
{
  pnut_settings_get_request_t in;
  uint8_t which = 0;

  if (!radio->started || radio->reading || radio->pending == 0 ||
      !pnut_client_connected(radio->client.client))
    {
      return;
    }

  while ((radio->pending & (1 << which)) == 0)
    {
      which++;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.owner, RADIO_OWNER, sizeof(in.owner));
  strlcpy(in.key, g_radio_keys[which], sizeof(in.key));
  if (pnut_settings_get(&radio->client, &in, 0, radio_got, radio) < 0)
    {
      radio_wait(radio);
      return;
    }

  radio->pending &= ~(1 << which);
  radio->current  = which;
  radio->reading  = true;
}

/****************************************************************************
 * Name: radio_settings, radio_setting
 *
 * Description:
 *   Settings is there (again); one of its settings changed.  A change that
 *   was missed may have been one of these.
 *
 ****************************************************************************/

static void radio_settings(FAR struct pnut_settings_client_s *client,
                           bool connected, FAR void *arg)
{
  if (connected)
    {
      radio_read_now(arg, RADIO_ALL);
    }
}

static void radio_setting(FAR struct pnut_settings_change_reader_s *reader,
                          FAR const pnut_settings_change_t *msg,
                          FAR void *arg)
{
  FAR struct mesh_radio_s *radio = arg;
  bool missed = radio->version != 0 && msg->version != radio->version + 1;
  uint8_t which = missed ? RADIO_ALL : 0;
  int i;

  radio->version = msg->version;
  for (i = 0; i < RADIO_SETTINGS; i++)
    {
      if (strcmp(msg->owner, RADIO_OWNER) == 0 &&
          (msg->key[0] == '\0' || strcmp(msg->key, g_radio_keys[i]) == 0))
        {
          which |= 1 << i;
        }
    }

  if (which != 0)
    {
      radio_read_now(radio, which);
    }
}

/****************************************************************************
 * Name: radio_said
 *
 * Description:
 *   What Radio says now.  Without a radio in it, it has none, or has only
 *   just started: nobody has the radio then, and the rest stays.
 *
 ****************************************************************************/

static void radio_said(FAR struct pnut_radio_info_reader_s *reader,
                       FAR const pnut_radio_info_t *msg, FAR void *arg)
{
  FAR struct mesh_radio_s *radio = arg;
  FAR const char *holder = "";
  bool changed;
  int i;

  for (i = 0; i < msg->radios_count && holder[0] == '\0'; i++)
    {
      holder = msg->radios[i].open ? msg->radios[i].program : "";
    }

  changed = strcmp(radio->holder, holder) != 0;
  strlcpy(radio->holder, holder, sizeof(radio->holder));

  if (msg->radios_count > 0)
    {
      changed        |= !radio->there || radio->airplane != msg->airplane;
      radio->there    = true;
      radio->airplane = msg->airplane;
      radio->unsaid   = msg->region[0] == '\0';
      changed        |= radio_unregion(radio);
      if (!radio->unsaid && !(radio->known && radio->region))
        {
          radio->region = true;
          radio->known  = true;
          changed       = true;
        }
    }

  if (changed)
    {
      radio_changed(radio);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_radio_start, mesh_radio_stop
 ****************************************************************************/

int mesh_radio_start(FAR struct mesh_radio_s *radio,
                     FAR struct pnut_module_s *module,
                     FAR const struct mesh_radio_config_s *config)
{
  FAR struct pnut_loop_s *loop = module->loop;
  int ret;

  memset(radio, 0, sizeof(*radio));
  radio->module = module;
  radio->config = *config;
  if (radio->config.retry == 0)
    {
      radio->config.retry = MESH_RADIO_RETRY;
    }

  radio->wait = radio->config.retry;
  ret = pnut_settings_change_subscribe(loop, radio_setting, radio,
                                       &radio->changes);
  if (ret < 0)
    {
      return ret;
    }

  ret = pnut_radio_info_subscribe(loop, radio_said, radio, &radio->topic);
  if (ret < 0)
    {
      pnut_settings_change_unsubscribe(&radio->changes);
      return ret;
    }

  ret = pnut_settings_connect(loop, config->settings, radio_settings, radio,
                              &radio->client);
  if (ret < 0)
    {
      pnut_radio_info_unsubscribe(&radio->topic);
      pnut_settings_change_unsubscribe(&radio->changes);
      return ret;
    }

  radio->started = true;
  return 0;
}

void mesh_radio_stop(FAR struct mesh_radio_s *radio)
{
  if (!radio->started)
    {
      return;
    }

  radio->started = false;
  if (radio->timer != NULL)
    {
      pnut_timer_cancel(radio->module->loop, radio->timer);
      radio->timer = NULL;
    }

  pnut_settings_disconnect(&radio->client);
  pnut_radio_info_unsubscribe(&radio->topic);
  pnut_settings_change_unsubscribe(&radio->changes);
}
