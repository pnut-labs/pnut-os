/****************************************************************************
 * pnut-os/src/telephony/telephony.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_TELEPHONY_TELEPHONY_H
#define __PNUT_OS_TELEPHONY_TELEPHONY_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/service.h>
#include <pnut/timer.h>

#include "pnut/audio.pnut.h"
#include "pnut/board.pnut.h"
#include "pnut/board.topics.h"
#include "pnut/network.topics.h"
#include "pnut/services.pnut.h"
#include "pnut/settings.pnut.h"
#include "pnut/settings.topics.h"
#include "pnut/telephony.pnut.h"
#include "pnut/telephony.settings.h"
#include "pnut/telephony.topics.h"
#include "pnut/time.topics.h"

#include "at.h"
#include "call.h"
#include "data.h"
#include "mux.h"
#include "transport.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TELEPHONY_SERVICE  "telephony"
#define TELEPHONY_PATH     24        /* A device file's name, at most */
#define TELEPHONY_ASKS     4         /* Callers waiting to be told apart */
#define TELEPHONY_RESTARTS 3         /* The modem's restarts in an hour */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The modem's lines (RFC 0030) */

enum telephony_line_e
{
  TELEPHONY_POWER = 0,            /* The supply's switch: the rail */
  TELEPHONY_KEY,                  /* The power key */
  TELEPHONY_RING,                 /* The ring indicator */
  TELEPHONY_DTR,
  TELEPHONY_LINES
};

struct telephony_config_s
{
  FAR const char *board;          /* Board's service: the modem and its
                                   * lines (RFC 0024) */
  FAR const char *services;       /* Service states': who calls */
  FAR const char *messages;       /* Messages': the sms transport, or
                                   * NULL for none */
  FAR const char *audio;          /* Audio's: a call's speaker (Route),
                                   * the call volume read from its setting
                                   * through Settings; NULL for none */

  /* The board's device that keeps the chip out of light sleep while it
   * is open (/dev/awake), held during a call: the modem's UART stops in
   * light sleep, and a call's audio reserves no codec.  NULL for none.
   */

  FAR const char *awake;

  /* The device, opened by the program: the UART, raw and not blocking,
   * at the modem's speed, as a descriptor or a negated errno value; a
   * line set and read, a negated errno value on failure
   */

  CODE int (*open_uart)(FAR void *arg, FAR const char *path);
  CODE int (*open_line)(FAR void *arg, FAR const char *path);
  CODE int (*set_line)(FAR void *arg, int fd, bool high);
  CODE int (*get_line)(FAR void *arg, int fd, FAR bool *high);
  FAR void *arg;

  /* Times, in ms; zero for the modem's own (telephony.c) */

  uint32_t boot;                  /* To its first answer after power-up */
  uint32_t off;                   /* To stop answering when shut down */
  uint32_t settle;                /* After that, before the rail goes */
  uint32_t key_on;                /* The key pressed to start it */
  uint32_t key_off;               /* and to stop it */
  uint32_t open;                  /* For a channel's answer */
  uint32_t ready;                 /* After the channels open, before
                                   * they answer */
  uint32_t wait;                  /* For Settings' values, at start */
  uint32_t sms_tick;              /* Between the transport's looks */

  /* Mobile data's link: pppd on the device, a fake in the tests; NULL for
   * no mobile data (data.h)
   */

  FAR const struct data_link_ops_s *link;

  /* How long Wi-Fi carries the traffic before mobile data's standby, in
   * ms; 0 for none
   */

  uint32_t data_wifi_hold;
};

/* A request kept while Service states says who sent it */

struct telephony_ask_s
{
  FAR struct telephony_s *tel;
  struct pnut_request_s req;
  uint16_t method;
  bool used;
  union
  {
    pnut_telephony_pin_request_t pin;
    pnut_telephony_puk_request_t puk;
    pnut_telephony_command_request_t command;
    pnut_telephony_dial_request_t dial;
    pnut_telephony_call_request_t call;
    pnut_telephony_mute_request_t mute;
    pnut_telephony_tones_request_t tones;
    pnut_telephony_hold_request_t hold;
  } in;
};

/* Telephony (RFC 0030): the modem powered, its UART multiplexed, its
 * state and the network's time announced, the SIM's PIN taken (step 1);
 * the SMS it receives delivered to Messages (step 2); calls (step 3);
 * mobile data (step 4).  The telephony program's one module.
 */

struct telephony_s
{
  struct pnut_module_s module;    /* First: the module is the telephony */
  struct telephony_config_s config;

  /* Board's description: the modem's UART, its lines, its bands */

  struct pnut_board_client_s board;
  bool board_open;
  bool described;
  bool modem;                     /* The description has one */
  char uart_path[TELEPHONY_PATH + 1];
  char line_path[TELEPHONY_LINES][TELEPHONY_PATH + 1];
  uint64_t lte_bands;             /* AT+CNBP's masks */
  uint64_t gsm_bands;

  /* The device */

  int uart;
  int line[TELEPHONY_LINES];
  bool writing;                   /* The UART is watched for room */

  /* Settings, Board's airplane mode, Service states */

  struct pnut_telephony_settings_s settings;
  bool settings_open;
  bool settings_read;
  bool enabled;                   /* As last acted on */
  bool gsm;
  struct pnut_airplane_mode_reader_s airplanes;
  bool airplanes_open;
  bool airplane;
  struct pnut_network_info_reader_s network;  /* Network's link in use */
  bool network_open;
  bool air_set;                   /* As the modem was last told */
  bool air_keeping;               /* AT+CFUN=4 given again, unanswered */
  uint64_t air_checked;           /* The backstop's last CFUN=4, ms */
  struct pnut_services_client_s services;
  bool services_open;
  struct telephony_ask_s asks[TELEPHONY_ASKS];

  /* What it serves and announces */

  struct pnut_telephony_server_s server;
  bool serving;
  FAR struct pnut_publisher_s *states;
  FAR struct pnut_publisher_s *times;
  pnut_telephony_info_t state;
  pnut_telephony_info_t published;
  bool announced;

  /* The modem */

  struct mux_s mux;
  struct at_s at;
  uint8_t step;                   /* enum telephony_step_e */
  FAR struct pnut_timer_s *timer; /* The step's */
  FAR struct pnut_timer_s *trial; /* GSM's two minutes */
  FAR struct pnut_timer_s *wait;  /* Settings', at start */
  uint64_t since;                 /* The step's start, in ms */
  uint8_t tries;
  uint8_t setup;                  /* The next of the settings */
  uint8_t after;                  /* What follows a power-down */
  uint64_t up_at;                 /* Its start, in ms */
  uint64_t refreshed;             /* Its state read last, in ms */
  uint8_t silent;                 /* Commands unanswered in a row */
  uint8_t nrestarts;
  uint64_t restarts[TELEPHONY_RESTARTS];
  int cereg;                      /* The registrations, LTE and GSM */
  int creg;
  bool refreshing;
  bool again;                     /* Refresh once more after this one */
  bool finishing;                 /* Asked to finish: powering down */
  bool down_key;                  /* Powering down without AT+CPOF */

  /* The network's time */

  bool nitz;                      /* The network sent it, this start */
  bool left_on;                   /* Found running: its clock read once */
  uint64_t nitz_at;               /* When, in ms */
  uint64_t clock_at;              /* The modem's clock read last */

  /* The sms transport (RFC 0029) */

  struct transport_s transport;

  /* Calls (RFC 0030, step 3), and their topic */

  struct call_s call;
  FAR struct pnut_publisher_s *calls;

  /* A call's audio: Audio's Route as the call wants the speaker (route),
   * what Audio took last known only from an OK answer (route_known), sent
   * again on a timer after a failed one and at each connection to Audio;
   * the call volume, Audio's setting volume.call (0 to 10), read through
   * Settings and its topic, given to the modem; the chip held awake
   * during a call (awake, a descriptor while held, else -1); the modem's
   * voice device as last given (AT+CSDVC)
   */

  struct pnut_audio_client_s audio;
  bool audio_open;
  bool audio_up;                  /* Connected */
  bool route;                     /* What the call wants */
  bool route_told;                /* What Audio took last */
  bool route_known;               /* and whether that is known */
  bool route_asked;               /* What the request out asks */
  bool routing;                   /* A request out */
  bool route_failed;              /* Since the last OK answer */
  FAR struct pnut_timer_s *route_timer;
  uint32_t route_backoff;         /* The timer's next wait, ms */
  struct pnut_settings_client_s volumes;
  bool volumes_open;
  struct pnut_settings_change_reader_s volume_changes;
  bool volume_changes_open;
  bool volume_reading;
  bool volume_again;
  uint8_t volume;
  int awake;
  uint8_t device;

  /* Mobile data (RFC 0030, step 4) */

  struct data_s data;

  /* Requests waiting for the modem */

  struct pnut_request_s pin_req;
  bool pin_pending;
  struct pnut_request_s command_req;
  bool command_pending;
  struct pnut_request_s hold_req;   /* Hold, until the modem's list is
                                     * read */
  bool hold_pending;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: telephony_init
 *
 * Description:
 *   Set up the module, to be added to the program's loop.
 *
 ****************************************************************************/

void telephony_init(FAR struct telephony_s *tel,
                    FAR const struct telephony_config_s *config);

/****************************************************************************
 * Name: telephony_deinit
 *
 * Description:
 *   After the loop's end: what the module holds outside the loop let go
 *   (mobile data's descriptors and buffer, once its link has ended).
 *
 ****************************************************************************/

void telephony_deinit(FAR struct telephony_s *tel);

/****************************************************************************
 * Name: tel_command_reads
 *
 * Description:
 *   Whether a line for the Command request only reads (RFC 0030), and so
 *   may pass through: AT and ATI; AT+<name>? and AT+<name>=?, but
 *   AT+COPS=?; and the few commands that read with no suffix (AT+CSQ,
 *   AT+CLCC...).  Never, in any form, the phone's and the SIM's
 *   identities (AT+CGSN, AT+CIMI...) nor the network's supplementary
 *   services (AT+CLIP, AT+CUSD...): telephony.c's g_tel_passes names
 *   them all.  The name is a letter, then 1 to 15 letters or digits.
 *   Case is ignored; nothing else may be in the line, before or after,
 *   not even a space.  Telephony's own commands never come here.
 *
 ****************************************************************************/

bool tel_command_reads(FAR const char *line);

#endif /* __PNUT_OS_TELEPHONY_TELEPHONY_H */
