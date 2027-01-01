/****************************************************************************
 * pnut-os/tests/unit/test_telephony.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Telephony (RFC 0030, step 1) against a fake modem: Board's description
 * names the modem and its lines; the modem answers once its rail is on
 * and its key pressed, takes AT+CMUX, opens 27.010's channels, answers the
 * commands on the AT channel, reports the network's time, and stops
 * answering after AT+CPOF.  The program powers it up, announces its state
 * and the time, and powers it down in order as it is asked to stop.  SMS
 * (step 2), calls (step 3) and mobile data (step 4) on the same modem; a
 * call's audio with Settings, a fake Audio, and a file of the test's as
 * the device that keeps the chip awake.  Numbers are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <arpa/inet.h>

#include <cmocka.h>

#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/audio.settings.h"
#include "pnut/services.pnut.h"

#include "board.h"
#include "messages.h"
#include "pnut_internal.h"
#include "settings.h"
#include "store.h"
#include "telephony.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define T_UTC   1793363696          /* 2026-10-30 12:34:56 UTC */

/* Wi-Fi carrying the traffic before mobile data's standby, in ms */

#define TEL_WIFI_HOLD 400

/* SMS in the modem's memory (the codec's own vectors, test_sms.c) */

#define T_SCTS    "62010321300040"
#define T_HELLO   "07917283010010F5040BC87238880900F1000099" \
                  "3092516195800AE8329BFD4697D9EC37"
#define T_LONG1   "00440B918421436587F90000" T_SCTS "090500037B0201D069"
#define T_LONG2   "00440B918421436587F90000" T_SCTS "090500037B0202D069"
#define T_STATUS  "000600"
#define T_DATA    "00040B918421436587F90004" T_SCTS "02CAFE"
#define T_ZIPPED  "00040B918421436587F90020" T_SCTS "02E834"
#define T_UCS2    "00040B918421436587F90008" T_SCTS "0401050119"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The fake modem, and what the test saw */

struct tel_test_s
{
  FAR struct pnut_loop_s *loop;
  struct board_s board;
  struct telephony_s tel;
  struct pnut_module_s module;
  struct pnut_telephony_info_reader_s infos;
  struct pnut_network_time_reader_s times;
  char dir[64];
  char path[96];

  /* The modem */

  int uart;                       /* Its end of the UART */
  int lines[2];                   /* The rail's and the key's files */
  bool rail;
  bool key;
  bool on;                        /* Booted, answering */
  bool mux;                       /* In 27.010 */
  bool silent;                    /* Asked to stop: answers nothing */
  bool no_sim;
  bool sim_pin;                   /* The SIM needs its PIN */
  bool left_on;                   /* On, in a multiplexer, at start */
  bool timed;                     /* The network's time sent */
  int cfun;                       /* 1 on the air, 4 off it */
  bool sim_air;                   /* Starts off the air, and goes on once
                                   * its SIM is ready, as the A7682E */
  uint64_t ready_at;              /* When its SIM answered ready */
  bool airplane;                  /* Airplane mode on, from the start */
  bool air_flip;                  /* Then back on the air by itself, out
                                   * of coverage */
  bool air_stubborn;              /* and staying there, CFUN=4 or not */
  bool flipped;
  int air_given;                  /* CFUN=4 given after the flip */
  FAR struct pnut_publisher_s *airplanes;
  FAR const char *clock;          /* Its clock, as +CCLK gives it */
  uint64_t clock_at;              /* When its clock was read */
  FAR const char *ignore;         /* A command left unanswered, once */
  bool no_ua;                     /* Opens no channel */
  bool off_seen;                  /* The rail went off with the modem off */
  int rails_off;                  /* Times the rail went off */
  char line[512];
  size_t llen;
  uint8_t frame[300];
  size_t flen;
  char commands[2048];            /* Every command, ';' after each */
  int kicks;                      /* Close-downs seen */

  /* SMS: the modem's memory, and Messages to deliver to */

  bool sms;
  struct messages_s messages;
  char store[96];
  int sms_total;                  /* The memory's slots */
  uint64_t sms_limit;             /* Messages' store's; 0 for 64 KB */
  FAR const char *slots[32];      /* Each slot's PDU, or NULL */
  FAR const char *sim_slots[32];  /* The SIM's memory, alike */
  int sim_total;                  /* Its slots; 0 for 25 */
  bool on_sim;                    /* AT+CMGR and AT+CMGD read the SIM's */
  int deletes;                    /* AT+CMGD seen */
  int cmgd_fail;                  /* AT+CMGD refused, so many times */
  uint64_t deleted_at;
  int expect_deletes;             /* Then the run ends */
  int cmti_after;                 /* Deletes before an SMS comes */
  int cmti_slot;                  /* Where it is stored; -1 none */
  FAR const char *cmti_pdu;
  int cmgs;                       /* SMS parts sent */
  int expect_cmgs;                /* Then the run ends */
  uint64_t cmgs_at;
  bool cmgs_fail;                 /* Every part refused */
  struct pnut_messages_change_reader_s ways;
  FAR const char *expect_states;  /* So told, the run ends */
  bool lose_told;                 /* The network goes as Messages is told
                                   * ready, and is back as it is told
                                   * waiting, that answer lost */
  bool refuse_told;               /* Messages refuses the first told */
  int tells;                      /* SetState, times answered; and
                                   * Telephony's own handler */
  pnut_messages_set_state_done_t told;
  char states[16];                /* The sms transport's, as they came on
                                   * the messages topic: w waiting, r
                                   * ready */

  /* As it described itself */

  pnut_messages_transport_t sms_way;
  bool texting;                   /* After the prompt, the PDU comes */

  /* Mobile data: channel 2 dials, PPP's bytes go both ways, and the
   * link is the test's
   */

  bool data;                      /* Wanted from the start */
  bool data_fail;                 /* ATD answered NO CARRIER */
  bool data_stop_up;              /* The program stops while data is up */
  bool data_left_on;              /* A call left in data mode at start */
  bool data_once;                 /* The run ends once data is on */
  bool clip_late;                 /* AT+CLIP=1 refused until PB DONE,
                                   * said while channel 2 dials */
  bool pb_done;
  int clips;                      /* AT+CLIP=1 seen */
  FAR const char *apn;            /* The access point's name, or NULL */
  bool data_connected;            /* Past CONNECT, till the hang-up */
  bool d2;                        /* AT&D2 given: DTR dropped hangs up;
                                   * else ignored, as the A7682E starts */
  bool hung_up;                   /* A call ended by DTR */
  bool again;                     /* Data off, then on again */
  int escapes;                    /* "+++" taken in data mode */
  int probes2;                    /* AT&D2 on channel 2 */
  bool dialing;                   /* ATD taken, CONNECT not yet sent */
  uint64_t connect_at;            /* When CONNECT goes */
  int connect_ms;                 /* After the dial; 0 for 300 */
  int dials;
  int hangups;
  int at_during_dial;             /* AT channel commands while dialing */
  int at_after_dial;
  int link_starts;
  int link_stops;
  int link_tty;                   /* The link's end of the terminal */
  int link_fd;                    /* Its records to the program */
  bool data_sent;                 /* PPP's test frames sent */
  bool data_done;                 /* Both arrived */
  uint64_t done_at;
  int data_at_stop;               /* The data state when the run ended */
  bool data_wifi;                 /* Wi-Fi carries the traffic, a while */
  FAR struct pnut_publisher_s *links;
  uint8_t wifi_step;
  uint64_t wifi_at;
  char line2[64];                 /* Channel 2's command line */
  size_t l2len;
  uint8_t from_modem[64];         /* What the link read from its end */
  size_t fm_len;
  uint8_t to_modem[64];           /* What channel 2 carried after CONNECT */
  size_t tm_len;
  struct data_link_ops_s link;

  /* Calls: Service states' Who, as the test sets it; a client of
   * Telephony's, its requests one at a time; the modem's one call
   */

  bool calls;                     /* The calls' run */
  bool emergency;                 /* or the emergency number's */
  bool command;                   /* or the pass-through's */
  bool command_ok;                /* Its answer: the modem said OK */
  bool data_call;                 /* or a call against mobile data's dial */
  bool data_later;                /* Data wanted once a call rings */
  uint64_t mark;                  /* A step's start */
  int dials_at;                   /* Channel 2's dials and probes then */
  int probes_at;
  struct pnut_services_server_s services;
  bool serving;
  FAR const char *who;            /* The caller's program; NULL: a shell */
  struct pnut_telephony_client_s client;
  bool client_open;
  struct pnut_telephony_call_reader_s callr;
  pnut_telephony_call_t call;     /* The call topic's last */
  int calls_seen;
  uint8_t cstep;
  bool asked;                     /* A request out */
  int status;                     /* Its answer's */
  uint32_t code;                  /* Its error's code */
  uint32_t got_id;
  char got_number[33];
  bool call_on;                   /* The modem has a call */
  bool call_in;
  int call_stat;                  /* As AT+CLCC gives it */
  char call_number[33];
  char vts[16];                   /* Tones sent */
  bool muted;
  int unmutes;

  /* A call's audio: Settings, where the test registers Audio's settings
   * and changes the call volume; a fake Audio, up only once the modem is,
   * that takes Route; the awake device, a file of the test's
   */

  bool call_audio;
  bool hold;                      /* Or Hold's run, and the shell's */
  bool waiter;                    /* A second call waits, listed while
                                   * the test's request is out */
  struct settings_s settings;
  char sdir[96];
  struct pnut_audio_settings_s asettings;
  bool asettings_open;
  struct pnut_audio_server_s audio;
  bool audio_serving;
  int takes;                      /* Route(modem) taken */
  bool routed;                    /* The last taken's */
  bool refuse_take;               /* Refuse the next Route(modem) */
  bool refuse_give;               /* Refuse the next Route(back) */
  int refusals;
  char awake[96];

  /* What the program announced */

  pnut_telephony_info_t info;
  int infos_seen;
  bool was_on;
  pnut_network_time_t time;
  int times_seen;
  uint64_t stop_at;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* 27.010's FCS over a header */

static uint8_t tel_test_fcs(FAR const uint8_t *p, size_t n)
{
  uint8_t crc = 0xff;
  int i;

  while (n-- > 0)
    {
      crc ^= *p++;
      for (i = 0; i < 8; i++)
        {
          crc = (crc & 1) ? (crc >> 1) ^ 0xe0 : crc >> 1;
        }
    }

  return 0xff - crc;
}

/* The modem's bytes to the program */

static void tel_test_send(FAR struct tel_test_s *t, FAR const void *buf,
                          size_t len)
{
  assert_int_equal(write(t->uart, buf, len), (ssize_t)len);
}

static void tel_test_frame(FAR struct tel_test_s *t, uint8_t dlci,
                           uint8_t ctrl, FAR const void *info, size_t n)
{
  uint8_t buf[140];

  assert_true(n <= 127);
  buf[0] = 0xf9;
  buf[1] = (dlci << 2) | 0x01;          /* The modem's answers: no C/R */
  buf[2] = ctrl;
  buf[3] = (n << 1) | 0x01;
  if (n > 0)
    {
      memcpy(buf + 4, info, n);
    }

  buf[4 + n] = tel_test_fcs(buf + 1, 3);
  buf[5 + n] = 0xf9;
  tel_test_send(t, buf, n + 6);
}

/* A part's PDU, after the prompt: sent, or refused */

static void tel_test_say(FAR struct tel_test_s *t, FAR const char *text);

static void tel_test_pdu(FAR struct tel_test_s *t, FAR const char *pdu)
{
  char line[32];

  strlcat(t->commands, "PDU;", sizeof(t->commands));
  assert_true(strlen(pdu) >= 2 * 8);
  if (t->cmgs_fail)
    {
      tel_test_say(t, "+CMS ERROR: 500");
    }
  else
    {
      snprintf(line, sizeof(line), "+CMGS: %d", ++t->cmgs);
      tel_test_say(t, line);
      tel_test_say(t, "OK");
    }

  t->cmgs_at = pnut_now();
}

/* A line of the modem's, plain or on the AT channel */

static void tel_test_say(FAR struct tel_test_s *t, FAR const char *text)
{
  char buf[600];
  int n;
  int i;

  n = snprintf(buf, sizeof(buf), "\r\n%s\r\n", text);
  assert_true(n < (int)sizeof(buf));
  if (t->mux)
    {
      /* A long line, as a PDU, in several frames */

      for (i = 0; i < n; i += 120)
        {
          tel_test_frame(t, 1, 0xef, buf + i, n - i < 120 ? n - i : 120);
        }
    }
  else
    {
      tel_test_send(t, buf, n);
    }
}

/* The modem's SMS commands: its memory chosen and counted, a slot read or
 * deleted; an SMS arriving after some deletes
 */

static bool tel_test_sms(FAR struct tel_test_s *t, FAR const char *cmd)
{
  char line[64];
  int used = 0;
  int n;
  int i;

  if (strcmp(cmd, "AT+CPMS=\"ME\",\"ME\",\"ME\"") == 0)
    {
      t->on_sim = false;
      for (i = 0; i < t->sms_total; i++)
        {
          used += t->slots[i] != NULL;
        }

      snprintf(line, sizeof(line), "+CPMS: %d,%d,%d,%d,%d,%d", used,
               t->sms_total, used, t->sms_total, used, t->sms_total);
      tel_test_say(t, line);
      tel_test_say(t, "OK");
      return true;
    }

  if (strcmp(cmd, "AT+CPMS=\"SM\",\"SM\",\"ME\"") == 0)
    {
      int total = t->sim_total != 0 ? t->sim_total : 25;
      int me    = 0;

      t->on_sim = true;
      for (i = 0; i < total; i++)
        {
          used += t->sim_slots[i] != NULL;
        }

      for (i = 0; i < t->sms_total; i++)
        {
          me += t->slots[i] != NULL;
        }

      snprintf(line, sizeof(line), "+CPMS: %d,%d,%d,%d,%d,%d", used, total,
               used, total, me, t->sms_total);
      tel_test_say(t, line);
      tel_test_say(t, "OK");
      return true;
    }

  if (strncmp(cmd, "AT+CMGR=", 8) == 0)
    {
      FAR const char **mem = t->on_sim ? t->sim_slots : t->slots;
      int total = t->on_sim ? (t->sim_total != 0 ? t->sim_total : 25) :
                  t->sms_total;

      n = atoi(cmd + 8);
      if (n >= 0 && n < total && mem[n] != NULL)
        {
          FAR const char *pdu = mem[n];
          unsigned int smsc;
          int len;

          /* The TPDU's octets: the SMSC's address not counted */

          assert_int_equal(sscanf(pdu, "%2x", &smsc), 1);
          len = (int)(strlen(pdu) / 2) - 1 - (int)smsc;
          snprintf(line, sizeof(line), "+CMGR: 0,,%d", len < 1 ? 1 : len);
          tel_test_say(t, line);
          tel_test_say(t, pdu);
        }

      tel_test_say(t, "OK");
      return true;
    }

  if (strncmp(cmd, "AT+CMGS=", 8) == 0)
    {
      static const char prompt[] = "\r\n> ";

      /* The prompt has no line end */

      t->texting = true;
      if (t->mux)
        {
          tel_test_frame(t, 1, 0xef, prompt, sizeof(prompt) - 1);
        }
      else
        {
          tel_test_send(t, prompt, sizeof(prompt) - 1);
        }

      return true;
    }

  if (strncmp(cmd, "AT+CMGD=", 8) == 0 && t->cmgd_fail > 0)
    {
      t->cmgd_fail--;
      tel_test_say(t, "+CMS ERROR: 500");
      return true;
    }

  if (strncmp(cmd, "AT+CMGD=", 8) == 0)
    {
      n = atoi(cmd + 8);
      if (t->on_sim && n >= 0 && n < 32)
        {
          t->sim_slots[n] = NULL;
        }
      else if (n >= 0 && n < t->sms_total)
        {
          t->slots[n] = NULL;
        }

      t->deletes++;
      t->deleted_at = pnut_now();
      tel_test_say(t, "OK");
      if (t->cmti_slot >= 0 && t->deletes == t->cmti_after)
        {
          t->slots[t->cmti_slot] = t->cmti_pdu;
          snprintf(line, sizeof(line), "+CMTI: \"ME\",%d", t->cmti_slot);
          t->cmti_slot = -1;
          tel_test_say(t, line);
        }

      return true;
    }

  return false;
}

/* The modem's call commands: its one call dialled (ringing there at
 * once; refused off the air), listed, answered, hung up, held; the
 * microphone muted; tones
 */

static bool tel_test_call(FAR struct tel_test_s *t, FAR const char *cmd)
{
  char line[80];

  if (strncmp(cmd, "ATD", 3) == 0 && cmd[strlen(cmd) - 1] == ';' &&
      t->cfun == 4)
    {
      tel_test_say(t, "+CME ERROR: operation not allowed");
      return true;
    }

  if (strncmp(cmd, "ATD", 3) == 0 && cmd[strlen(cmd) - 1] == ';')
    {
      t->call_on   = true;
      t->call_in   = false;
      t->call_stat = 3;
      snprintf(t->call_number, sizeof(t->call_number), "%.*s",
               (int)strlen(cmd) - 4, cmd + 3);
      tel_test_say(t, "OK");
      return true;
    }

  if (strcmp(cmd, "AT+CLCC") == 0)
    {
      if (t->call_on)
        {
          snprintf(line, sizeof(line), "+CLCC: 1,%d,%d,0,0,\"%s\",%d",
                   t->call_in, t->call_stat, t->call_number,
                   t->call_number[0] == '+' ? 145 : 129);
          tel_test_say(t, line);
        }

      if (t->call_on && t->waiter && t->asked)
        {
          tel_test_say(t, "+CLCC: 2,1,5,0,0,\"5550123\",129");
        }

      tel_test_say(t, "OK");
      return true;
    }

  if (strcmp(cmd, "ATA") == 0)
    {
      if (t->call_on && t->call_stat == 4)
        {
          t->call_stat = 0;
          tel_test_say(t, "OK");
          tel_test_say(t, "VOICE CALL: BEGIN");
        }
      else
        {
          tel_test_say(t, "NO CARRIER");
        }

      return true;
    }

  if (strcmp(cmd, "AT+CHUP") == 0)
    {
      tel_test_say(t, "OK");
      if (t->call_on)
        {
          t->call_on = false;
          tel_test_say(t, "VOICE CALL: END: 000004");
        }

      return true;
    }

  if (strncmp(cmd, "AT+CMUT=", 8) == 0)
    {
      t->muted = cmd[8] == '1';
      t->unmutes += !t->muted;
      tel_test_say(t, "OK");
      return true;
    }

  if (strncmp(cmd, "AT+VTS=", 7) == 0)
    {
      strlcat(t->vts, cmd + 7, sizeof(t->vts));
      tel_test_say(t, "OK");
      return true;
    }

  /* One call: on hold, or off it */

  if (strcmp(cmd, "AT+CHLD=2") == 0)
    {
      if (t->call_on && (t->call_stat == 0 || t->call_stat == 1))
        {
          t->call_stat = t->call_stat == 0 ? 1 : 0;
          tel_test_say(t, "OK");
        }
      else
        {
          tel_test_say(t, "+CME ERROR: operation not allowed");
        }

      return true;
    }

  return false;
}

/* A command, as the modem answers it */

static void tel_test_command(FAR struct tel_test_s *t, FAR const char *cmd)
{
  strlcat(t->commands, cmd, sizeof(t->commands));
  strlcat(t->commands, ";", sizeof(t->commands));

  if (t->silent || !t->on)
    {
      return;
    }

  if (t->ignore != NULL && strcmp(cmd, t->ignore) == 0)
    {
      t->ignore = NULL;
      return;
    }

  if (strcmp(cmd, "AT+CPOF") == 0)
    {
      tel_test_say(t, "OK");
      t->silent = true;
      return;
    }

  if (tel_test_sms(t, cmd) || tel_test_call(t, cmd))
    {
      return;
    }

  if (strncmp(cmd, "AT+CMUX=", 8) == 0)
    {
      tel_test_say(t, "OK");
      t->mux  = true;
      t->flen = 0;
      return;
    }

  if (strcmp(cmd, "AT+CLIP=1") == 0)
    {
      t->clips++;
      if (t->clip_late && !t->pb_done)
        {
          tel_test_say(t, "+CME ERROR: SIM busy");
          return;
        }
    }

  if (strcmp(cmd, "AT+CPIN?") == 0)
    {
      tel_test_say(t, t->no_sim ? "+CME ERROR: SIM not inserted" :
                   t->sim_pin ? "+CPIN: SIM PIN" : "+CPIN: READY");
      if (t->sim_pin)
        {
          tel_test_say(t, "OK");
        }
      else if (!t->no_sim)
        {
          tel_test_say(t, "OK");
          if (t->ready_at == 0)
            {
              t->ready_at = pnut_now();
              if (t->sim_air)
                {
                  t->cfun = 1;    /* On the air with its SIM */
                }
            }
        }

      return;
    }

  if (strcmp(cmd, "AT+CFUN=4") == 0 || strcmp(cmd, "AT+CFUN=1") == 0)
    {
      if (t->flipped && cmd[8] == '4')
        {
          t->air_given++;
        }

      if (!t->flipped || !t->air_stubborn)
        {
          t->cfun = cmd[8] - '0';
        }

      /* Off the air: its call dropped, nothing said */

      if (t->cfun == 4)
        {
          t->call_on = false;
        }

      tel_test_say(t, "OK");
      return;
    }

  if (strcmp(cmd, "AT+CSQ") == 0)
    {
      tel_test_say(t, "+CSQ: 20,99");
    }
  else if (strcmp(cmd, "AT+CEREG?") == 0)
    {
      tel_test_say(t, t->cfun == 4 || t->flipped ? "+CEREG: 2,0" :
                   "+CEREG: 2,1,\"1A2B\",\"01A2B3C4\",7");
    }
  else if (strcmp(cmd, "AT+CREG?") == 0)
    {
      tel_test_say(t, "+CREG: 2,0");
    }
  else if (strcmp(cmd, "AT+COPS?") == 0)
    {
      tel_test_say(t, t->cfun == 4 || t->flipped ? "+COPS: 0" :
                   "+COPS: 0,0,\"Test\",7");
    }
  else if (strcmp(cmd, "AT+CNBP?") == 0)
    {
      tel_test_say(t, "+CNBP: 0x0000000000000180,0x00000000000800C5");
    }
  else if (strcmp(cmd, "AT+CNMP?") == 0)
    {
      tel_test_say(t, "+CNMP: 2");
    }
  else if (strcmp(cmd, "AT+CFUN?") == 0)
    {
      tel_test_say(t, t->cfun == 4 ? "+CFUN: 4" : "+CFUN: 1");
    }
  else if (strcmp(cmd, "AT+CCLK?") == 0)
    {
      tel_test_say(t, t->clock != NULL ? t->clock :
                   "+CCLK: \"26/10/30,13:34:56+04\"");
      t->clock_at = pnut_now();
    }

  tel_test_say(t, "OK");

  /* Once registered, the network's time, once */

  if (strcmp(cmd, "AT+COPS?") == 0 && !t->timed && t->cfun != 4)
    {
      t->timed = true;
      tel_test_say(t, "+CTZE: \"+04\",0,\"2026/10/30,13:34:56\"");
    }
}

/* Bytes of a command line, plain or from the AT channel */

static void tel_test_text(FAR struct tel_test_s *t, FAR const uint8_t *p,
                          size_t n)
{
  size_t i;

  for (i = 0; i < n; i++)
    {
      if (t->texting && (p[i] == 0x1a || p[i] == 0x1b))
        {
          /* The PDU ends with Ctrl-Z; ESC drops it */

          t->line[t->llen] = '\0';
          t->texting = false;
          if (p[i] == 0x1a)
            {
              tel_test_pdu(t, t->line);
            }

          t->llen = 0;
        }
      else if (p[i] == '\r')
        {
          t->line[t->llen] = '\0';
          if (t->llen > 0)
            {
              tel_test_command(t, t->line);
            }

          t->llen = 0;
        }
      else if (p[i] != '\n' && t->llen < sizeof(t->line) - 1)
        {
          t->line[t->llen++] = p[i];
        }
    }
}

/* Channel 2: "AT" and the dial, then PPP's bytes */

static void tel_test_data(FAR struct tel_test_s *t, FAR const uint8_t *p,
                          size_t n)
{
  size_t i;

  if (t->data_connected)
    {
      if (n == 3 && memcmp(p, "+++", 3) == 0)
        {
          t->escapes++;
          t->data_connected = false;
          tel_test_frame(t, 2, 0xef, "\r\nOK\r\n", 6);
          return;
        }

      for (i = 0; i < n && t->tm_len < sizeof(t->to_modem); i++)
        {
          t->to_modem[t->tm_len++] = p[i];
        }

      return;
    }

  for (i = 0; i < n; i++)
    {
      if (p[i] != '\r')
        {
          if (t->l2len < sizeof(t->line2) - 1)
            {
              t->line2[t->l2len++] = (char)p[i];
            }

          continue;
        }

      t->line2[t->l2len] = '\0';
      t->l2len = 0;
      if (strcmp(t->line2, "AT") == 0)
        {
          tel_test_frame(t, 2, 0xef, "\r\nOK\r\n", 6);
        }
      else if (strcmp(t->line2, "AT&D2") == 0 ||
               strcmp(t->line2, "ATH&D2") == 0)
        {
          t->probes2 += t->line2[2] == '&';
          t->d2 = true;
          tel_test_frame(t, 2, 0xef, "\r\nOK\r\n", 6);
        }
      else if (strcmp(t->line2, "ATD*99***1#") == 0)
        {
          t->dials++;
          if (t->data_fail)
            {
              tel_test_frame(t, 2, 0xef, "\r\nNO CARRIER\r\n", 14);
              continue;
            }

          /* CONNECT a moment later; meanwhile a report on the AT channel
           * asks for a refresh, whose commands must wait
           */

          t->dialing    = true;
          t->connect_at = pnut_now() +
                          (t->connect_ms > 0 ? t->connect_ms : 300);
          tel_test_say(t, "+CEREG: 1");
        }
    }
}

/* The test's link, in place of pppd: its end of the terminal read, and
 * its records written as the test goes
 */

static void tel_test_link_read(FAR struct pnut_loop_s *loop, int fd,
                               uint32_t events, FAR void *arg)
{
  FAR struct tel_test_s *t = arg;
  ssize_t n;

  n = read(fd, t->from_modem + t->fm_len,
           sizeof(t->from_modem) - t->fm_len);
  if (n > 0)
    {
      t->fm_len += n;
    }
}

static void tel_test_link_tell(FAR struct tel_test_s *t, uint8_t event)
{
  struct data_event_s ev;

  memset(&ev, 0, sizeof(ev));
  ev.event = event;
  if (event == DATA_LINK_UP)
    {
      strlcpy(ev.ifname, "ppp0", sizeof(ev.ifname));
      ev.local.s_addr  = htonl(0x0a000001);
      ev.dns[1].s_addr = htonl(0x0a000035);   /* The first not given */
    }

  assert_int_equal(write(t->link_fd, &ev, sizeof(ev)), sizeof(ev));
}

static int tel_test_link_start(FAR void *arg, FAR const char *tty, int fd)
{
  FAR struct tel_test_s *t = arg;

  t->link_starts++;
  t->link_tty = open(tty, O_RDWR | O_NOCTTY | O_NONBLOCK);
  assert_true(t->link_tty >= 0);
  assert_int_equal(pnut_loop_watch(t->loop, t->link_tty, EPOLLIN,
                                   tel_test_link_read, t), 0);
  t->link_fd = fd;
  tel_test_link_tell(t, DATA_LINK_UP);
  return 0;
}

static void tel_test_link_stop(FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  t->link_stops++;
  pnut_loop_unwatch(t->loop, t->link_tty);
  close(t->link_tty);
  t->link_tty = -1;
  tel_test_link_tell(t, DATA_LINK_ENDED);
}

/* A whole frame from the program */

static void tel_test_on_frame(FAR struct tel_test_s *t)
{
  uint8_t dlci = t->frame[1] >> 2;
  uint8_t ctrl = t->frame[2] & ~0x10;
  size_t n = t->frame[3] >> 1;

  if (ctrl == 0x2f)
    {
      if (!t->no_ua)
        {
          tel_test_frame(t, dlci, 0x73, NULL, 0); /* SABM: UA */
        }
    }
  else if (ctrl == 0xef && dlci == 0)
    {
      if ((t->frame[4] & ~0x02) == 0xc1)          /* Close-down */
        {
          t->kicks++;
          t->mux = false;
        }
      else if ((t->frame[4] & ~0x02) == 0xe1 && n >= 4 &&
               (t->frame[6] >> 2) == 2 && t->frame[7] == 0x89)
        {
          t->hangups++;                           /* MSC: DTR dropped */
          if (t->d2 && (t->data_connected || t->dialing))
            {
              t->hung_up        = true;
              t->data_connected = false;
              t->dialing        = false;
              tel_test_frame(t, 2, 0xef, "\r\nNO CARRIER\r\n", 14);
            }
        }
    }
  else if (ctrl == 0xef && dlci == 1)
    {
      if (t->dialing)
        {
          t->at_during_dial++;
        }
      else if (t->data_connected)
        {
          t->at_after_dial++;
        }

      tel_test_text(t, t->frame + 4, n);
    }
  else if (ctrl == 0xef && dlci == 2)
    {
      tel_test_data(t, t->frame + 4, n);
    }
}

/* The modem reads its UART */

static void tel_test_uart(FAR struct pnut_loop_s *loop, int fd,
                          uint32_t events, FAR void *arg)
{
  FAR struct tel_test_s *t = arg;
  uint8_t buf[256];
  ssize_t n;
  ssize_t i;

  n = read(fd, buf, sizeof(buf));
  if (n <= 0 || !t->on)
    {
      return;                     /* Off: its UART is not powered */
    }

  if (!t->mux)
    {
      tel_test_text(t, buf, n);
      return;
    }

  for (i = 0; i < n; i++)
    {
      /* A flag, unless the length says the frame goes on: the length
       * octet itself is 0xf9 for 124 bytes
       */

      if (buf[i] == 0xf9 &&
          (t->flen <= 2 ||
           (t->flen >= 4 && t->flen >= 5 + (size_t)(t->frame[3] >> 1))))
        {
          if (t->flen >= 5)
            {
              t->frame[t->flen++] = 0xf9;
              tel_test_on_frame(t);
              t->flen = 0;
              if (!t->mux)
                {
                  /* Plain AT from the next byte on: a CR ends the
                   * close-down as a line
                   */

                  tel_test_text(t, buf + i + 1, n - i - 1);
                  return;
                }

              continue;
            }

          t->flen = 0;
          t->frame[t->flen++] = 0xf9;
          continue;
        }

      if (t->flen > 0 && t->flen < sizeof(t->frame) - 1)
        {
          t->frame[t->flen++] = buf[i];
        }
    }
}

/* The modem's lines: the rail, and the key, which starts it when pressed
 * and released with the rail on
 */

static int tel_test_open_uart(FAR void *arg, FAR const char *path)
{
  FAR struct tel_test_s *t = arg;
  int sv[2];

  assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
  fcntl(sv[0], F_SETFL, O_NONBLOCK);
  t->uart = sv[1];
  assert_int_equal(pnut_loop_watch(t->loop, t->uart, EPOLLIN,
                                   tel_test_uart, t), 0);
  return sv[0];
}

static int tel_test_open_line(FAR void *arg, FAR const char *path)
{
  FAR struct tel_test_s *t = arg;
  int fd = open("/dev/null", O_RDWR);

  assert_true(fd >= 0);
  if (strcmp(path, "/dev/test_pwr") == 0)
    {
      t->lines[0] = fd;
    }
  else
    {
      assert_string_equal(path, "/dev/test_key");
      t->lines[1] = fd;
    }

  return fd;
}

static int tel_test_set_line(FAR void *arg, int fd, bool high)
{
  FAR struct tel_test_s *t = arg;

  if (fd == t->lines[0])
    {
      if (t->rail && !high)
        {
          /* Cut only once the modem has shut down, never while it runs */

          t->rails_off++;
          t->off_seen = !t->on || t->silent;
          if (t->no_ua)
            {
              pnut_loop_stop(t->loop, 0);
            }
        }

      t->rail = high;
      if (!high)
        {
          t->on     = false;
          t->mux    = false;
          t->silent = false;
        }
    }
  else
    {
      assert_int_equal(fd, t->lines[1]);
      if (t->key && !high && t->rail && !t->on)
        {
          t->on   = true;         /* Booted at once */
          t->cfun = t->sim_air ? 4 : 1;
        }

      t->key = high;
    }

  return 0;
}

static int tel_test_get_line(FAR void *arg, int fd, FAR bool *high)
{
  FAR struct tel_test_s *t = arg;

  *high = fd == t->lines[0] ? t->rail : t->key;
  return 0;
}

/* What the program announces */

static void tel_test_info(FAR struct pnut_telephony_info_reader_s *reader,
                          FAR const pnut_telephony_info_t *msg,
                          FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  t->info = *msg;
  t->infos_seen++;
  if (msg->modem == PNUT_TELEPHONY_INFO_MODEM_ON &&
      msg->registration == PNUT_TELEPHONY_INFO_REGISTRATION_HOME &&
      msg->operator_name[0] != '\0')
    {
      t->was_on = true;
    }
}

static void tel_test_time(FAR struct pnut_network_time_reader_s *reader,
                          FAR const pnut_network_time_t *msg,
                          FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  if (msg->taken != 0)
    {
      t->time = *msg;
      t->times_seen++;
    }
}

/* Once the modem is on and the time is in, the program is asked to stop,
 * as NxInit does
 */

/* Network's link in use, as its topic says */

static void tel_test_link(FAR struct tel_test_s *t,
                          pnut_network_info_link_t link)
{
  pnut_network_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.link = link;
  if (link != PNUT_NETWORK_INFO_LINK_NO_LINK)
    {
      msg.metered = link == PNUT_NETWORK_INFO_LINK_MOBILE;
      msg.address = htonl(0xc0a80102);
    }

  assert_int_equal(pnut_network_info_publish(t->links, &msg), 0);
  t->wifi_at = pnut_now();
  t->wifi_step++;
}

/* Data up; Wi-Fi in use for less than the hold, then gone: the call
 * kept; Wi-Fi in use again: standby after the hold, the call hung up;
 * Wi-Fi gone, the hang-up long over: dialled again, up
 */

static void tel_test_wifi_tick(FAR struct tel_test_s *t,
                               FAR struct pnut_loop_s *loop)
{
  uint64_t since = pnut_now() - t->wifi_at;

  switch (t->wifi_step)
    {
      case 0:
        if (t->info.data == PNUT_TELEPHONY_INFO_DATA_DATA_ON)
          {
            tel_test_link(t, PNUT_NETWORK_INFO_LINK_WIFI);
          }
        break;

      case 1:
        if (since >= TEL_WIFI_HOLD / 4)
          {
            tel_test_link(t, PNUT_NETWORK_INFO_LINK_NO_LINK);
          }
        break;

      case 2:
        if (since >= TEL_WIFI_HOLD * 3 / 2)
          {
            assert_int_equal(t->hangups, 0);
            assert_int_equal(t->dials, 1);
            assert_int_equal(t->info.data, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
            tel_test_link(t, PNUT_NETWORK_INFO_LINK_WIFI);
          }
        break;

      case 3:
        if (t->info.data == PNUT_TELEPHONY_INFO_DATA_DATA_STANDBY &&
            t->hung_up && t->link_stops > 0)
          {
            assert_true(since >= TEL_WIFI_HOLD);
            assert_int_equal(t->info.data_address, 0);
            t->wifi_at = pnut_now();
            t->wifi_step++;
          }
        break;

      case 4:                     /* The hang-up over: standby, idle */
        if (since >= DATA_DTR_MS + 500)
          {
            assert_int_equal(t->info.data,
                             PNUT_TELEPHONY_INFO_DATA_DATA_STANDBY);
            assert_int_equal(t->dials, 1);
            tel_test_link(t, PNUT_NETWORK_INFO_LINK_NO_LINK);
          }
        break;

      case 5:
        if (t->info.data == PNUT_TELEPHONY_INFO_DATA_DATA_ON &&
            t->stop_at == 0)
          {
            t->data_at_stop = t->info.data;
            t->stop_at      = pnut_now();
            pnut_loop_stop(loop, 0);
          }
        break;
    }
}

/* Service states' Who, as the test sets it */

static void tel_test_who(FAR struct pnut_services_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_services_who_request_t *in,
                         FAR void *arg)
{
  FAR struct tel_test_s *t = arg;
  pnut_services_who_reply_t out;

  memset(&out, 0, sizeof(out));
  if (t->who == NULL)
    {
      out.shell = true;
    }
  else
    {
      strlcpy(out.name, t->who, sizeof(out.name));
    }

  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_tel_test_services =
{
  .who = tel_test_who,
};

/* The call topic */

static void tel_test_calltopic(FAR struct pnut_telephony_call_reader_s *r,
                               FAR const pnut_telephony_call_t *msg,
                               FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  t->call = *msg;
  t->calls_seen++;
}

/* Calls' requests, one at a time, and their answers */

static void tel_test_answered(FAR struct tel_test_s *t, int status,
                              FAR const pnut_error_t *err)
{
  t->status = status;
  t->code   = err != NULL ? err->code : 0;
  t->asked  = false;
}

static void tel_test_dialled(FAR struct pnut_telephony_client_s *client,
                             int status,
                             FAR const pnut_telephony_call_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  t->got_id = out != NULL ? out->id : 0;
  tel_test_answered(t, status, err);
}

static void tel_test_replied(FAR struct pnut_telephony_client_s *client,
                             int status,
                             FAR const pnut_telephony_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  tel_test_answered(arg, status, err);
}

static void tel_test_informed(FAR struct pnut_telephony_client_s *client,
                              int status,
                              FAR const pnut_telephony_call_info_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  t->got_id = out != NULL ? out->id : 0;
  strlcpy(t->got_number, out != NULL ? out->number : "?",
          sizeof(t->got_number));
  tel_test_answered(t, status, err);
}

static void tel_test_passed(FAR struct pnut_telephony_client_s *client,
                            int status,
                            FAR const pnut_telephony_command_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  t->command_ok = out != NULL && out->ok;
  tel_test_answered(t, status, err);
}

static void tel_test_asking(FAR struct tel_test_s *t)
{
  t->asked  = true;
  t->status = -1;
  t->code   = 0;
}

static void tel_test_dial(FAR struct tel_test_s *t, FAR const char *number)
{
  pnut_telephony_dial_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, number, sizeof(in.number));
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_dial(&t->client, &in, 2000,
                                       tel_test_dialled, t), 0);
}

/* A line through the Command request, from the shell (who NULL) */

static void tel_test_pass(FAR struct tel_test_s *t, FAR const char *line)
{
  pnut_telephony_command_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.command, line, sizeof(in.command));
  tel_test_asking(t);
  t->command_ok = false;
  assert_int_equal(pnut_telephony_command(&t->client, &in, 2000,
                                          tel_test_passed, t), 0);
}

static void tel_test_call_info(FAR struct tel_test_s *t)
{
  pnut_telephony_call_info_request_t in;

  memset(&in, 0, sizeof(in));
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_call_info(&t->client, &in, 2000,
                                            tel_test_informed, t), 0);
}

static void tel_test_answer(FAR struct tel_test_s *t, uint32_t id)
{
  pnut_telephony_call_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = id;
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_answer(&t->client, &in, 2000,
                                         tel_test_replied, t), 0);
}

static void tel_test_hang_up(FAR struct tel_test_s *t, uint32_t id)
{
  pnut_telephony_call_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = id;
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_hang_up(&t->client, &in, 2000,
                                          tel_test_replied, t), 0);
}

static void tel_test_mute(FAR struct tel_test_s *t, uint32_t id, bool on)
{
  pnut_telephony_mute_request_t in;

  memset(&in, 0, sizeof(in));
  in.id    = id;
  in.muted = on;
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_mute(&t->client, &in, 2000,
                                       tel_test_replied, t), 0);
}

static void tel_test_hold(FAR struct tel_test_s *t, uint32_t id,
                          bool held)
{
  pnut_telephony_hold_request_t in;

  memset(&in, 0, sizeof(in));
  in.id   = id;
  in.held = held;
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_hold(&t->client, &in, 2000,
                                       tel_test_replied, t), 0);
}

static void tel_test_tones(FAR struct tel_test_s *t, uint32_t id,
                           FAR const char *tones)
{
  pnut_telephony_tones_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = id;
  strlcpy(in.tones, tones, sizeof(in.tones));
  tel_test_asking(t);
  assert_int_equal(pnut_telephony_send_tones(&t->client, &in, 2000,
                                             tel_test_replied, t), 0);
}

/* A ringing call, as the modem tells of it */

static void tel_test_ring(FAR struct tel_test_s *t, FAR const char *number,
                          bool clip)
{
  char line[64];

  t->call_on   = true;
  t->call_in   = true;
  t->call_stat = 4;
  strlcpy(t->call_number, number, sizeof(t->call_number));
  tel_test_say(t, "RING");
  if (clip)
    {
      snprintf(line, sizeof(line), "+CLIP: \"%s\",129,,,,0", number);
      tel_test_say(t, line);
    }
}

/* The calls' run, a step at a time: a step returns to wait, and breaks
 * to go on to the next
 */

static void tel_test_calls_tick(FAR struct tel_test_s *t,
                                FAR struct pnut_loop_s *loop)
{
  pnut_airplane_mode_t air;

  if (t->asked)
    {
      return;
    }

  switch (t->cstep)
    {
      case 0:                     /* On, no call: a stranger may not */
        if (!t->was_on || t->calls_seen == 0)
          {
            return;
          }

        assert_int_equal(t->call.state, PNUT_TELEPHONY_CALL_STATE_IDLE);
        assert_int_equal(t->call.id, 0);
        t->who = "media";
        tel_test_dial(t, "+15550100");
        break;

      case 1:                     /* Contacts may read, not call */
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_TELEPHONY_ERROR_CODE_DENIED);
        t->who = "data";
        tel_test_dial(t, "+15550100");
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        tel_test_call_info(t);
        break;

      case 3:                     /* The Phone app: no codes yet */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 0);
        assert_string_equal(t->got_number, "");
        t->who = "org.pnut.phone";
        tel_test_dial(t, "*#06#");
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_null(strstr(t->commands, "ATD*#06#"));
        tel_test_dial(t, "+15550100");
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 1);
        assert_non_null(strstr(t->commands, "ATD+15550100;"));
        break;

      case 6:                     /* Ringing there; answered there */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ALERTING)
          {
            return;
          }

        assert_int_equal(t->call.id, 1);
        assert_false(t->call.incoming);
        assert_true(t->call.began > 0);
        t->call_stat = 0;
        tel_test_say(t, "VOICE CALL: BEGIN");
        break;

      case 7:
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
          {
            return;
          }

        assert_true(t->call.answered > 0);
        t->who = "data";
        tel_test_call_info(t);
        break;

      case 8:                     /* Muted, tones, hung up */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 1);
        assert_string_equal(t->got_number, "+15550100");
        t->who = "org.pnut.phone";
        tel_test_mute(t, 1, true);
        break;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!t->call.muted)
          {
            return;
          }

        assert_true(t->muted);
        tel_test_tones(t, 0, "12#");
        break;

      case 10:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (strcmp(t->vts, "12#") != 0)
          {
            return;
          }

        tel_test_hang_up(t, 0);
        break;

      case 11:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED ||
            t->unmutes == 0)
          {
            return;
          }

        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
        assert_false(t->call.muted);
        assert_true(t->call.ended >= t->call.answered);
        assert_false(t->muted);

        /* Ringing here; the system UI answers */

        tel_test_ring(t, "5550199", true);
        break;

      case 12:
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_INCOMING)
          {
            return;
          }

        assert_int_equal(t->call.id, 2);
        assert_true(t->call.incoming);
        t->who = "ui";
        tel_test_answer(t, 2);
        break;

      case 13:                    /* Ended there */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
          {
            return;
          }

        t->call_on = false;
        tel_test_say(t, "NO CARRIER");
        break;

      case 14:                    /* Withheld, given up on */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED)
          {
            return;
          }

        assert_int_equal(t->call.id, 2);
        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_REMOTE);
        tel_test_ring(t, "", false);
        break;

      case 15:
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_INCOMING)
          {
            return;
          }

        assert_int_equal(t->call.id, 3);
        tel_test_call_info(t);
        break;

      case 16:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 3);
        assert_string_equal(t->got_number, "");
        t->call_on = false;
        tel_test_say(t, "NO CARRIER");
        break;

      case 17:                    /* Under way as airplane mode comes */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED)
          {
            return;
          }

        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_MISSED);
        assert_int_equal(t->call.answered, 0);
        tel_test_dial(t, "5550111");
        break;

      case 18:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 4);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ALERTING)
          {
            return;
          }

        memset(&air, 0, sizeof(air));
        air.on = true;
        assert_int_equal(pnut_airplane_mode_publish(t->airplanes, &air), 0);
        break;

      case 19:
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED)
          {
            return;
          }

        assert_int_equal(t->call.id, 4);
        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_LOST);
        t->stop_at = pnut_now();
        pnut_loop_stop(loop, 0);
        break;

      default:
        return;
    }

  t->cstep++;
}

/* The emergency number's run, as the calls' */

static void tel_test_emergency_tick(FAR struct tel_test_s *t,
                                    FAR struct pnut_loop_s *loop)
{
  if (t->asked)
    {
      return;
    }

  switch (t->cstep)
    {
      case 0:                     /* On, the SIM locked, off the air */
        if (t->info.modem != PNUT_TELEPHONY_INFO_MODEM_ON ||
            t->info.sim != PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN ||
            t->cfun != 4 || t->calls_seen == 0)
          {
            return;
          }

        assert_int_not_equal(t->info.registration,
                             PNUT_TELEPHONY_INFO_REGISTRATION_HOME);
        t->who = "org.pnut.phone";
        tel_test_dial(t, "112");
        break;

      case 1:                     /* Telephony refused nothing */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 1);
        assert_non_null(strstr(t->commands, "ATD112;"));
        break;

      case 2:                     /* The modem did */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED)
          {
            return;
          }

        assert_int_equal(t->call.id, 1);
        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_FAILED);
        tel_test_call_info(t);
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->got_id, 1);
        assert_string_equal(t->got_number, "112");
        t->stop_at = pnut_now();
        pnut_loop_stop(loop, 0);
        break;

      default:
        return;
    }

  t->cstep++;
}

/* The pass-through's run: lines that would dial or answer, joined to a
 * read or with the "AT" left out, refused INVALID with the modem up and
 * never sent to it; one that reads, and that Telephony never sends
 * itself, sent and answered
 */

static void tel_test_command_tick(FAR struct tel_test_s *t,
                                  FAR struct pnut_loop_s *loop)
{
  if (t->asked)
    {
      return;
    }

  switch (t->cstep)
    {
      case 0:                     /* On, the SIM ready */
        if (!t->was_on || t->info.sim != PNUT_TELEPHONY_INFO_SIM_READY ||
            t->calls_seen == 0)
          {
            return;
          }

        tel_test_pass(t, "AT+CSQ;D112;");
        break;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "A");    /* ATA */
        break;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "D112;");
        break;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "atd112;");
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "at+cops=?");
        break;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "AT+CGSN?");   /* An identity */
        break;

      case 6:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "AT+CSQ\x1b");  /* A control character */
        break;

      case 7:                     /* Too long, once AT is added */
        {
          char line[256];

          assert_int_equal(t->status, PNUT_STATUS_INVALID);
          memset(line, 'C', sizeof(line) - 1);
          line[sizeof(line) - 1] = '\0';
          tel_test_pass(t, line);
        }
        break;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        tel_test_pass(t, "at+cgmr");
        break;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->command_ok);
        assert_non_null(strstr(t->commands, "at+cgmr;"));
        assert_null(strstr(t->commands, "ATD"));
        assert_null(strstr(t->commands, "atd"));
        assert_null(strstr(t->commands, "D112"));
        assert_true(strncmp(t->commands, "ATA;", 4) != 0);
        assert_null(strstr(t->commands, ";ATA;"));
        assert_null(strstr(t->commands, "=?"));
        assert_null(strstr(t->commands, "CGSN"));
        assert_null(strstr(t->commands, "\x1b"));
        assert_null(strstr(t->commands, "CCCC"));
        t->stop_at = pnut_now();
        pnut_loop_stop(loop, 0);
        break;

      default:
        return;
    }

  t->cstep++;
}

/* A call against mobile data's dial: the Phone app dials while channel
 * 2 dials (its CONNECT slow); or, data_later, data is wanted while a call
 * rings here.  The call ends; data dials then.
 */

static void tel_test_data_call_tick(FAR struct tel_test_s *t,
                                    FAR struct pnut_loop_s *loop)
{
  if (t->asked)
    {
      return;
    }

  switch (t->cstep)
    {
      case 0:
        if (!t->data_later)
          {
            /* Channel 2 dials: the Phone app too.  Data's next dial
             * connects at once
             */

            if (!t->dialing)
              {
                return;
              }

            t->connect_ms = 0;
            t->mark       = pnut_now();
            t->dials_at   = t->dials;
            t->probes_at  = t->probes2;
            t->who        = "org.pnut.phone";
            tel_test_dial(t, "+15550100");
            t->cstep = 1;
            return;
          }

        /* Registered, data not wanted yet: a call rings here */

        if (!t->was_on || t->calls_seen == 0 ||
            t->info.registration != PNUT_TELEPHONY_INFO_REGISTRATION_HOME)
          {
            return;
          }

        assert_int_equal(t->dials, 0);
        tel_test_ring(t, "+15550123", true);
        t->cstep = 5;
        return;

      case 1:                     /* ATD long before CONNECT would come */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (strstr(t->commands, "ATD+15550100;") == NULL)
          {
            return;
          }

        assert_true(pnut_now() - t->mark < 2000);
        assert_int_equal(t->at_during_dial, 0);
        assert_true(t->hangups >= 1);
        assert_int_equal(t->tel.data.fails, 0);
        break;

      case 2:                     /* Ringing there: answered there */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ALERTING)
          {
            return;
          }

        t->call_stat = 0;
        t->mark      = pnut_now();
        break;

      case 3:                     /* A while in the call: no dial */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE ||
            pnut_now() - t->mark < 1500)
          {
            return;
          }

        assert_int_equal(t->dials, t->dials_at);
        assert_int_equal(t->probes2, t->probes_at);
        assert_false(t->dialing);
        tel_test_hang_up(t, t->call.id);
        t->cstep = 7;
        return;

      case 5:                     /* Ringing here: data wanted now */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_INCOMING)
          {
            return;
          }

        data_want(&t->tel.data, true, "");
        t->mark = pnut_now();
        break;

      case 6:                     /* A while, the call read: no dial */
        if (pnut_now() - t->mark < 1500)
          {
            return;
          }

        assert_int_equal(t->call.state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
        assert_int_equal(t->dials, 0);
        assert_int_equal(t->probes2, 0);
        assert_int_equal(t->info.data, PNUT_TELEPHONY_INFO_DATA_CONNECTING);
        t->dials_at = 0;
        t->who      = "ui";
        tel_test_hang_up(t, t->call.id);
        break;

      case 7:                     /* Ended: data dials once, and is up */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->info.data != PNUT_TELEPHONY_INFO_DATA_DATA_ON)
          {
            return;
          }

        assert_int_equal(t->call.state, PNUT_TELEPHONY_CALL_STATE_ENDED);
        assert_int_equal(t->dials, t->dials_at + 1);
        assert_int_equal(t->tel.data.fails, 0);
        t->stop_at = pnut_now();
        pnut_loop_stop(loop, 0);
        break;

      default:
        return;
    }

  t->cstep++;
}

/* Hold's run, and the shell's answer and hang-up (the call under way, id
 * 0, as `telephony answer` and `telephony hangup` send them): Hold
 * refused before the call is answered, to the shell and the Phone app,
 * and while a second call waits, which only the list Hold reads first
 * may show; the system UI's holds and resumes it, the call topic's held
 * following the modem
 */

static void tel_test_hold_tick(FAR struct tel_test_s *t,
                               FAR struct pnut_loop_s *loop)
{
  if (t->asked)
    {
      return;
    }

  switch (t->cstep)
    {
      case 0:                     /* Ringing here */
        if (!t->was_on || t->calls_seen == 0)
          {
            return;
          }

        tel_test_ring(t, "5550199", true);
        break;

      case 1:                     /* Not answered yet: no hold */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_INCOMING)
          {
            return;
          }

        assert_true(t->call.number_known);
        t->who = "ui";
        tel_test_hold(t, 0, true);
        break;

      case 2:                     /* The shell answers */
        assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
        assert_int_equal(t->code, PNUT_TELEPHONY_ERROR_CODE_NO_CALL);
        t->who = NULL;
        tel_test_answer(t, 0);
        break;

      case 3:                     /* Neither the Phone app nor the shell */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
          {
            return;
          }

        t->who = "org.pnut.phone";
        tel_test_hold(t, 0, true);
        break;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_int_equal(t->code, PNUT_TELEPHONY_ERROR_CODE_DENIED);
        t->who = NULL;
        tel_test_hold(t, 0, true);
        break;

      case 5:                     /* A second call waits, from now: the
                                   * modem lists it only while Hold is
                                   * out, so it is the list Hold reads
                                   * first that shows it (or, should a
                                   * regular read fall in that moment,
                                   * that one, refusing it as well;
                                   * test_call checks Hold's own read
                                   * alone) */
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        assert_null(strstr(t->commands, "AT+CHLD"));
        t->waiter = true;
        t->who    = "ui";
        tel_test_hold(t, t->call.id, true);
        break;

      case 6:                     /* Refused, no AT+CHLD=2 */
        assert_int_equal(t->status, PNUT_STATUS_BUSY);
        assert_int_equal(t->code, PNUT_TELEPHONY_ERROR_CODE_WAITING);
        assert_null(strstr(t->commands, "AT+CHLD"));
        assert_false(t->call.held);
        t->waiter = false;
        break;

      case 7:                     /* Gone: the system UI holds */
        if (t->tel.call.waiting)
          {
            return;
          }

        tel_test_hold(t, t->call.id, true);
        break;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!t->call.held)
          {
            return;
          }

        assert_int_equal(t->call_stat, 1);
        assert_int_equal(t->call.state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
        tel_test_hold(t, 0, false);
        break;

      case 9:                     /* and resumes; the shell hangs up */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.held)
          {
            return;
          }

        assert_int_equal(t->call_stat, 0);
        t->who = NULL;
        tel_test_hang_up(t, 0);
        break;

      case 10:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED)
          {
            return;
          }

        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
        assert_false(t->call.held);
        t->stop_at = pnut_now();
        pnut_loop_stop(loop, 0);
        break;

      default:
        return;
    }

  t->cstep++;
}

/* The fake Audio: Route taken, as Audio does */

static void tel_test_route(FAR struct pnut_audio_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_audio_route_request_t *in,
                           FAR void *arg)
{
  FAR struct tel_test_s *t = arg;
  pnut_audio_reply_t out;

  /* Refused once, as asked: as if Audio could not be reached */

  if ((in->modem && t->refuse_take) || (!in->modem && t->refuse_give))
    {
      t->refuse_take = t->refuse_take && !in->modem;
      t->refuse_give = t->refuse_give && in->modem;
      t->refusals++;
      pnut_audio_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                      PNUT_AUDIO_ERROR_CODE_NONE, "not now");
      return;
    }

  t->takes += in->modem;
  t->routed = in->modem;
  memset(&out, 0, sizeof(out));
  pnut_audio_route_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_audio_handlers_s g_tel_test_audio =
{
  .route = tel_test_route,
};

/* A call's audio, a step at a time as the calls' run: the voice device
 * given at setup, and again as its setting changes; the speaker asked of
 * Audio once it is up, and asked again after Audio refused it, to take
 * it and to give it back; the modem's gain from the call volume at the
 * dial and as it changes mid-call, not once the call is over; the chip
 * held awake from the dial and from the ring until the call ends, by the
 * caller or as it is lost
 */

static void tel_test_audio_tick(FAR struct tel_test_s *t,
                                FAR struct pnut_loop_s *loop)
{
  pnut_airplane_mode_t air;

  if (t->asked)
    {
      return;
    }

  switch (t->cstep)
    {
      case 0:                     /* Set up: the voice device, no gain */
        if (!t->was_on || t->calls_seen == 0 ||
            !pnut_settings_cache_ready(&t->asettings.cache))
          {
            return;
          }

        assert_non_null(strstr(t->commands, "AT+CSDVC=1;"));
        assert_null(strstr(t->commands, "AT+CSDVC=3"));
        assert_null(strstr(t->commands, "AT+COUTGAIN"));
        assert_int_equal(t->tel.awake, -1);
        assert_int_equal(t->tel.volume, 6);

        /* The speaker phone's voice device, as the settings' cache tells
         * Telephony of a change
         */

        t->tel.settings.values.call_device = 3;
        t->tel.settings.cache.changed(&t->tel.settings.cache,
                                      PNUT_TELEPHONY_SETTINGS_CALL_DEVICE,
                                      t->tel.settings.cache.arg);

        assert_int_equal(pnut_audio_serve(loop, "audio", 0,
                                          &g_tel_test_audio, t, &t->audio),
                         0);
        t->audio_serving = true;
        t->refuse_take   = true;
        t->who = "org.pnut.phone";
        tel_test_dial(t, "+15550100");
        break;

      case 1:                     /* Dialled: gain 4 of volume 6, awake */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ALERTING)
          {
            return;
          }

        assert_non_null(strstr(t->commands, "AT+CSDVC=3;"));
        assert_non_null(strstr(t->commands, "AT+COUTGAIN=4;"));
        assert_true(t->tel.awake >= 0);
        break;

      case 2:                     /* The speaker, refused, asked again */
        if (!t->routed)
          {
            return;
          }

        assert_int_equal(t->refusals, 1);
        assert_int_equal(t->takes, 1);
        assert_int_equal(pnut_audio_settings_set_volume_call(&t->asettings,
                                                             10, NULL, NULL),
                         0);
        break;

      case 3:                     /* Mid-call: gain 7 of volume 10 */
        if (strstr(t->commands, "AT+COUTGAIN=7;") == NULL)
          {
            return;
          }

        t->refuse_give = true;
        tel_test_hang_up(t, 0);
        break;

      case 4:                     /* Ended: given back, the refusal asked
                                   * again; asleep again */
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED || t->routed)
          {
            return;
          }

        assert_int_equal(t->refusals, 2);
        assert_int_equal(t->takes, 1);
        assert_int_equal(t->tel.awake, -1);
        assert_int_equal(pnut_audio_settings_set_volume_call(&t->asettings,
                                                             2, NULL, NULL),
                         0);
        break;

      case 5:                     /* No call: the volume read, no gain */
        if (t->tel.volume != 2)
          {
            return;
          }

        assert_null(strstr(t->commands, "AT+COUTGAIN=1;"));
        tel_test_ring(t, "5550199", true);
        break;

      case 6:                     /* Ringing: awake, the speaker not yet */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_INCOMING)
          {
            return;
          }

        assert_true(t->tel.awake >= 0);
        assert_false(t->routed);
        memset(&air, 0, sizeof(air));
        air.on = true;
        assert_int_equal(pnut_airplane_mode_publish(t->airplanes, &air), 0);
        break;

      case 7:                     /* Lost: asleep again */
        if (t->call.state != PNUT_TELEPHONY_CALL_STATE_ENDED)
          {
            return;
          }

        assert_int_equal(t->call.reason, PNUT_TELEPHONY_CALL_REASON_LOST);
        assert_int_equal(t->tel.awake, -1);
        assert_int_equal(t->takes, 1);
        assert_false(t->routed);
        t->stop_at = pnut_now();
        pnut_loop_stop(loop, 0);
        break;

      default:
        return;
    }

  t->cstep++;
}

static void tel_test_tick(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct tel_test_s *t = arg;

  if (t->air_flip && !t->flipped && t->ready_at != 0 &&
      pnut_now() - t->ready_at > 300)
    {
      t->flipped = true;
      t->cfun    = 1;
      tel_test_say(t, "+CEREG: 0");     /* Not registered: no change */
    }

  if (t->clip_late && t->dialing && !t->pb_done)
    {
      t->pb_done = true;
      tel_test_say(t, "PB DONE");
    }

  if (t->dialing && pnut_now() >= t->connect_at)
    {
      t->dialing        = false;
      t->data_connected = true;
      tel_test_frame(t, 2, 0xef, "\r\nCONNECT 150000000\r\n", 21);
    }

  if (t->data_wifi)
    {
      tel_test_wifi_tick(t, loop);
      return;
    }

  if (t->data_call)
    {
      tel_test_data_call_tick(t, loop);
      return;
    }

  if (t->calls && t->emergency)
    {
      tel_test_emergency_tick(t, loop);
      return;
    }

  if (t->calls && t->call_audio)
    {
      tel_test_audio_tick(t, loop);
      return;
    }

  if (t->calls && t->hold)
    {
      tel_test_hold_tick(t, loop);
      return;
    }

  if (t->calls && t->command)
    {
      tel_test_command_tick(t, loop);
      return;
    }

  if (t->calls)
    {
      tel_test_calls_tick(t, loop);
      return;
    }

  if (t->data)
    {
      /* Up: a PPP frame each way, then data off (or the program asked to
       * stop); a failed dial: its hang-up
       */

      if (t->info.data == PNUT_TELEPHONY_INFO_DATA_DATA_ON &&
          !t->data_sent && !t->data_left_on && !t->data_once)
        {
          t->data_sent = true;
          assert_int_equal(t->info.data_address, htonl(0x0a000001));
          assert_int_equal(t->info.data_dns_count, 1);
          assert_int_equal(t->info.data_dns[0], htonl(0x0a000035));
          tel_test_frame(t, 2, 0xef, "\x7e\xff\x03he\rl\nlo\x7e", 11);
          assert_int_equal(write(t->link_tty, "\x7e\xff\x03wo\rr\nld\x7e",
                                 11), 11);
          return;
        }

      if (t->data_sent && !t->data_done && t->fm_len >= 11 &&
          t->tm_len >= 11)
        {
          t->data_done = true;
          t->done_at   = pnut_now();
          if (t->data_stop_up)
            {
              t->data_at_stop = t->info.data;
              t->stop_at      = pnut_now();
              pnut_loop_stop(loop, 0);
            }
          else
            {
              data_want(&t->tel.data, false, "");
            }

          return;
        }

      /* Off: on again, which dials again */

      if (t->data_done && !t->data_stop_up && !t->again &&
          t->hangups > 0 &&
          t->info.data == PNUT_TELEPHONY_INFO_DATA_DATA_OFF)
        {
          assert_int_equal(t->info.data_address, 0);
          assert_int_equal(t->info.data_dns_count, 0);
          t->again = true;
          data_want(&t->tel.data, true, "");
          return;
        }

      if (t->stop_at == 0 &&
          (((t->again || t->data_left_on || t->data_once) &&
            t->info.data == PNUT_TELEPHONY_INFO_DATA_DATA_ON &&
            (!t->clip_late || t->clips >= 2)) ||
           (t->data_fail && t->hangups > 0 &&
            t->info.data == PNUT_TELEPHONY_INFO_DATA_CONNECTING) ||
           (t->apn != NULL && !t->data_once && t->tel.data.fails > 0)))
        {
          t->data_at_stop = t->info.data;
          t->stop_at      = pnut_now();
          pnut_loop_stop(loop, 0);
        }

      return;
    }

  if (t->sms)
    {
      /* Every SMS dealt with, and a moment for anything more */

      if (t->stop_at == 0 && t->deletes >= t->expect_deletes &&
          (t->expect_states == NULL ||
           strcmp(t->states, t->expect_states) == 0) &&
          (t->expect_cmgs == 0 || t->cmgs >= t->expect_cmgs ||
           (t->cmgs_fail && t->cmgs_at != 0)) &&
          pnut_now() - t->deleted_at > 300 &&
          pnut_now() - t->cmgs_at > 300)
        {
          t->stop_at = pnut_now();
          pnut_loop_stop(loop, 0);
        }

      return;
    }

  if (t->stop_at == 0 &&
      ((t->was_on && t->times_seen > 0) ||
       (t->airplane && t->ready_at != 0 &&
        pnut_now() - t->ready_at > (t->air_flip ? 1000 : 500)) ||
       (t->was_on && t->clock_at != 0 && pnut_now() - t->clock_at > 200) ||
       (t->no_sim && t->info.reason ==
        PNUT_TELEPHONY_INFO_REASON_NO_SIM &&
        t->info.modem == PNUT_TELEPHONY_INFO_MODEM_OFF)))
    {
      t->stop_at = pnut_now();
      pnut_loop_stop(loop, 0);
    }
}

static void tel_test_stop(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* Telephony tells Messages its sms transport's state (the linker's
 * --wrap): passed on, or, when a test asks for it, made one that Messages
 * refuses, or its answer lost on its way, the network going and coming
 * meanwhile
 */

static FAR struct tel_test_s *g_told;

int __real_pnut_messages_set_state(FAR struct pnut_messages_client_s *client,
                                   FAR const pnut_messages_state_request_t
                                   *in, uint32_t timeout,
                                   pnut_messages_set_state_done_t done,
                                   FAR void *arg);
int __wrap_pnut_messages_set_state(FAR struct pnut_messages_client_s *client,
                                   FAR const pnut_messages_state_request_t
                                   *in, uint32_t timeout,
                                   pnut_messages_set_state_done_t done,
                                   FAR void *arg);

static void tel_test_told(FAR struct pnut_messages_client_s *client,
                          int status, FAR const pnut_messages_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct tel_test_s *t = g_told;

  t->tells++;
  if (t->refuse_told)
    {
      assert_int_equal(status == PNUT_STATUS_OK, t->tells > 1);
      t->told(client, status, out, err, arg);
      return;
    }

  assert_int_equal(status, PNUT_STATUS_OK);
  if (t->tells <= 2)
    {
      t->tel.state.registration = t->tells == 1 ?
        PNUT_TELEPHONY_INFO_REGISTRATION_SEARCHING :
        PNUT_TELEPHONY_INFO_REGISTRATION_HOME;
    }

  t->told(client, t->tells == 2 ? PNUT_STATUS_TIMEOUT : status,
          t->tells == 2 ? NULL : out, err, arg);
}

int __wrap_pnut_messages_set_state(FAR struct pnut_messages_client_s *client,
                                   FAR const pnut_messages_state_request_t
                                   *in, uint32_t timeout,
                                   pnut_messages_set_state_done_t done,
                                   FAR void *arg)
{
  pnut_messages_state_request_t bad;

  if (g_told != NULL && (g_told->lose_told || g_told->refuse_told))
    {
      g_told->told = done;
      done = tel_test_told;
      if (g_told->refuse_told && g_told->tells == 0)
        {
          bad = *in;
          bad.state     = PNUT_MESSAGES_TRANSPORT_STATE_QUIET;
          bad.reason[0] = '\0';   /* Quiet, and no reason: refused */
          in = &bad;
        }
    }

  return __real_pnut_messages_set_state(client, in, timeout, done, arg);
}

/* The sms transport on the messages topic */

static void tel_test_ways(FAR struct pnut_messages_change_reader_s *reader,
                          FAR const pnut_messages_change_t *msg,
                          FAR void *arg)
{
  FAR struct tel_test_s *t = arg;
  size_t n = strlen(t->states);
  char state;

  if (msg->transports_count == 0)
    {
      return;
    }

  assert_string_equal(msg->transports[0].transport, "sms");
  t->sms_way = t->messages.transports[0].about;
  state = msg->transports[0].state == PNUT_MESSAGES_TRANSPORT_STATE_READY ?
          'r' : 'w';
  if (n + 1 < sizeof(t->states) && (n == 0 || t->states[n - 1] != state))
    {
      t->states[n] = state;
    }
}

static int tel_test_start(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct tel_test_s *t = (FAR struct tel_test_s *)
    ((FAR uint8_t *)module - offsetof(struct tel_test_s, module));

  assert_int_equal(pnut_telephony_info_subscribe(loop, tel_test_info, t,
                                                 &t->infos), 0);
  assert_int_equal(pnut_network_time_subscribe(loop, tel_test_time, t,
                                               &t->times), 0);
  if (t->sms)
    {
      assert_int_equal(pnut_messages_change_subscribe(loop, tel_test_ways, t,
                                                      &t->ways), 0);
    }

  assert_int_equal(pnut_timer_start(loop, 20, 20, tel_test_tick, t, NULL),
                   0);
  if (t->airplane)
    {
      pnut_airplane_mode_t msg;

      memset(&msg, 0, sizeof(msg));
      msg.on = true;
      assert_int_equal(pnut_airplane_mode_advertise(loop, &t->airplanes), 0);
      assert_int_equal(pnut_airplane_mode_publish(t->airplanes, &msg), 0);
    }

  if (t->data && !t->data_later)
    {
      data_want(&t->tel.data, true, t->apn != NULL ? t->apn : "");
    }

  if (t->data_wifi)
    {
      assert_int_equal(pnut_network_info_advertise(loop, &t->links), 0);
    }

  if (t->calls)
    {
      assert_int_equal(pnut_services_serve(loop, "services", 0,
                                           &g_tel_test_services, t,
                                           &t->services), 0);
      t->serving = true;
      assert_int_equal(pnut_telephony_connect(loop, TELEPHONY_SERVICE, NULL,
                                              t, &t->client), 0);
      t->client_open = true;
      assert_int_equal(pnut_telephony_call_subscribe(loop,
                                                     tel_test_calltopic,
                                                     t, &t->callr), 0);
      if (t->airplanes == NULL)
        {
          assert_int_equal(pnut_airplane_mode_advertise(loop,
                                                        &t->airplanes), 0);
        }
    }

  if (t->call_audio)
    {
      assert_int_equal(pnut_audio_settings_open(module, NULL, NULL,
                                                &t->asettings), 0);
      t->asettings_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void tel_test_stop_module(FAR struct pnut_module_s *module,
                                 FAR struct pnut_loop_s *loop)
{
  FAR struct tel_test_s *t = (FAR struct tel_test_s *)
    ((FAR uint8_t *)module - offsetof(struct tel_test_s, module));

  pnut_telephony_info_unsubscribe(&t->infos);
  pnut_network_time_unsubscribe(&t->times);
  if (t->sms)
    {
      pnut_messages_change_unsubscribe(&t->ways);
    }

  if (t->calls)
    {
      pnut_telephony_call_unsubscribe(&t->callr);
    }

  if (t->client_open)
    {
      pnut_telephony_disconnect(&t->client);
      t->client_open = false;
    }

  if (t->serving)
    {
      pnut_services_close(&t->services);
      t->serving = false;
    }

  if (t->airplanes != NULL)
    {
      pnut_topic_unadvertise(t->airplanes);
      t->airplanes = NULL;
    }

  if (t->links != NULL)
    {
      pnut_topic_unadvertise(t->links);
      t->links = NULL;
    }

  if (t->asettings_open)
    {
      pnut_audio_settings_close(&t->asettings);
      t->asettings_open = false;
    }

  if (t->audio_serving)
    {
      pnut_audio_close(&t->audio);
      t->audio_serving = false;
    }
}

/* Board's description: the modem on its UART, with its rail and key */

static void tel_test_describe(FAR struct tel_test_s *t)
{
  FAR pnut_board_description_t *d = calloc(1, sizeof(*d));
  FAR pnut_board_part_t *part;
  uint8_t buffer[PNUT_BOARD_DESCRIPTION_SIZE];
  pb_ostream_t stream;
  FILE *f;

  assert_non_null(d);
  part = &d->parts[d->parts_count++];
  part->kind = PNUT_BOARD_PART_KIND_MODEM;
  strlcpy(part->name, "modem", sizeof(part->name));
  strlcpy(part->chip, "A7682E", sizeof(part->chip));
  strlcpy(part->device, "/dev/test_uart", sizeof(part->device));
  part->which_detail                    = PNUT_BOARD_PART_MODEM_TAG;
  part->detail.modem.lte_bands.size     = 3;
  part->detail.modem.lte_bands.bytes[0] = 0xc5;   /* 1, 3, 7, 8 */
  part->detail.modem.lte_bands.bytes[1] = 0x00;
  part->detail.modem.lte_bands.bytes[2] = 0x08;   /* 20 */
  part->detail.modem.gsm_bands_count    = 2;
  part->detail.modem.gsm_bands[0]       = PNUT_BOARD_MODEM_GSM_GSM_900;
  part->detail.modem.gsm_bands[1]       = PNUT_BOARD_MODEM_GSM_DCS_1800;

  d->lines_count = 2;
  d->lines[0].kind = PNUT_BOARD_PART_KIND_MODEM;
  strlcpy(d->lines[0].part, "modem", sizeof(d->lines[0].part));
  d->lines[0].role = PNUT_BOARD_LINE_ROLE_POWER;
  strlcpy(d->lines[0].device, "/dev/test_pwr", sizeof(d->lines[0].device));
  d->lines[1].kind = PNUT_BOARD_PART_KIND_MODEM;
  strlcpy(d->lines[1].part, "modem", sizeof(d->lines[1].part));
  d->lines[1].role = PNUT_BOARD_LINE_ROLE_POWER_KEY;
  strlcpy(d->lines[1].device, "/dev/test_key", sizeof(d->lines[1].device));

  stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
  assert_true(pb_encode(&stream, PNUT_BOARD_DESCRIPTION_FIELDS, d));
  f = fopen(t->path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buffer, 1, stream.bytes_written, f),
                   stream.bytes_written);
  fclose(f);
  free(d);
}

static FAR struct tel_test_s *tel_test_new(void)
{
  static int n;
  FAR struct tel_test_s *t = calloc(1, sizeof(*t));

  /* A directory of each test's own: one that fails leaves its own */

  assert_non_null(t);
  g_told       = NULL;
  t->uart      = -1;
  t->lines[0]  = -1;
  t->lines[1]  = -1;
  t->cmti_slot = -1;
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-tel-%d-%d", (int)getpid(),
           n++);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  snprintf(t->path, sizeof(t->path), "%s/board.pb", t->dir);
  snprintf(t->store, sizeof(t->store), "%s/store", t->dir);
  tel_test_describe(t);
  return t;
}

static void tel_test_free(FAR struct tel_test_s *t)
{
  static FAR const char * const topics[] =
  {
    "telephony", "network_time", "airplane_mode", "settings", "messages",
    "network", "call"
  };

  char path[128 + 256];
  struct dirent *de;
  size_t i;
  DIR *d;

  /* Messages' store */

  d = opendir(t->store);
  if (d != NULL)
    {
      while ((de = readdir(d)) != NULL)
        {
          if (de->d_name[0] != '.')
            {
              snprintf(path, sizeof(path), "%s/%s", t->store, de->d_name);
              unlink(path);
            }
        }

      closedir(d);
      rmdir(t->store);
    }

  for (i = 0; i < sizeof(topics) / sizeof(topics[0]); i++)
    {
      snprintf(path, sizeof(path), "%s/topic.%s/last", t->dir, topics[i]);
      unlink(path);
      snprintf(path, sizeof(path), "%s/topic.%s", t->dir, topics[i]);
      rmdir(path);
    }

  if (t->call_audio)
    {
      snprintf(path, sizeof(path), "rm -rf %s", t->sdir);
      assert_int_equal(system(path), 0);
      unlink(t->awake);
    }

  unlink(t->path);
  assert_int_equal(rmdir(t->dir), 0);
  free(t);
}

/* Run the program, Board and the test's module, for 15 s at most */

static int tel_test_run(FAR struct tel_test_s *t)
{
  struct pnut_loop_config_s config;
  struct board_config_s bconfig;
  struct telephony_config_s tconfig;
  int ret;

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  config.finish = 10000;

  /* The program's (main.c: 4 more of each).  The test's own share the
   * loop (Board, its services, its client and readers), so a run with
   * calls and data at once shows the program's are enough.
   */

  config.fds    = CONFIG_PNUT_LIB_FDS + 7;
  config.timers = CONFIG_PNUT_LIB_TIMERS + 7;

  /* Settings and a fake Audio share it too, for a call's audio */

  if (t->call_audio)
    {
      config.fds    += 8;
      config.timers += 4;
    }

  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  bconfig.path = t->path;
  board_init(&t->board, &bconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->board.module), 0);

  if (t->call_audio)
    {
      struct settings_config_s sconfig;
      FILE *f;

      snprintf(t->sdir, sizeof(t->sdir), "%s/s", t->dir);
      assert_int_equal(mkdir(t->sdir, 0700), 0);
      snprintf(t->awake, sizeof(t->awake), "%s/awake", t->dir);
      f = fopen(t->awake, "w");
      assert_non_null(f);
      fclose(f);

      memset(&sconfig, 0, sizeof(sconfig));
      sconfig.dir              = t->sdir;
      sconfig.limits.owners    = 4;
      sconfig.limits.per_owner = 16;
      sconfig.limits.secrets   = 2;
      sconfig.delay            = 20;
      settings_init(&t->settings, &sconfig);
      assert_int_equal(pnut_module_add(t->loop, &t->settings.module), 0);
    }

  memset(&tconfig, 0, sizeof(tconfig));
  tconfig.board     = BOARD_SERVICE;
  tconfig.open_uart = tel_test_open_uart;
  tconfig.open_line = tel_test_open_line;
  tconfig.set_line  = tel_test_set_line;
  tconfig.get_line  = tel_test_get_line;
  tconfig.arg       = t;
  tconfig.settle    = 50;
  tconfig.key_off   = 50;
  tconfig.ready     = 20;
  tconfig.wait      = 50;
  tconfig.open      = 50;
  if (t->calls)
    {
      tconfig.services = "services";
    }

  if (t->call_audio)
    {
      tconfig.audio = "audio";
      tconfig.awake = t->awake;
    }

  if (t->data)
    {
      t->link.start = tel_test_link_start;
      t->link.stop  = tel_test_link_stop;
      t->link.arg   = t;
      t->link_tty   = -1;
      tconfig.link  = &t->link;
    }

  if (t->data_wifi)
    {
      tconfig.data_wifi_hold = TEL_WIFI_HOLD;
    }

  if (t->sms)
    {
      struct messages_config_s mconfig;

      memset(&mconfig, 0, sizeof(mconfig));
      mconfig.dir    = t->store;
      mconfig.limit  = t->sms_limit != 0 ? t->sms_limit : 64 * 1024;
      mconfig.segmax = STORE_SEGMENT_MAX;
      mconfig.retry  = 100;
      messages_init(&t->messages, &mconfig);
      assert_int_equal(pnut_module_add(t->loop, &t->messages.module), 0);
      tconfig.messages = MESSAGES_SERVICE;
      tconfig.sms_tick = 200;
    }

  telephony_init(&t->tel, &tconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->tel.module), 0);
  if (getenv("TEL_DEBUG") != NULL)
    {
      t->tel.module.level = PNUT_LOG_DEBUG;
    }

  memset(&t->module, 0, sizeof(t->module));
  t->module.name  = "test";
  t->module.start = tel_test_start;
  t->module.stop  = tel_test_stop_module;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  pnut_timer_start(t->loop, 15000, 0, tel_test_stop, NULL, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  telephony_deinit(&t->tel);
  if (t->sms)
    {
      messages_deinit(&t->messages);
    }

  if (t->call_audio)
    {
      settings_deinit(&t->settings);
    }

  if (t->uart >= 0)
    {
      close(t->uart);
    }

  return ret;
}

/****************************************************************************
 * Name: test_telephony_life
 *
 * Description:
 *   Powered up from off; the multiplexer's channels opened; the settings
 *   given; the SIM ready and the network found, announced; the network's
 *   time announced; and, asked to stop, powered down in order: AT+CPOF,
 *   then the rail once it stopped answering.
 *
 ****************************************************************************/

static void test_telephony_life(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  assert_int_equal(tel_test_run(t), 0);

  /* Up, through the multiplexer, its settings, the SIM and the network */

  assert_true(t->was_on);
  assert_non_null(strstr(t->commands, "AT+CMUX=0,0,5,127;"));
  assert_non_null(strstr(t->commands, "AT+CEMODE=2;"));
  assert_non_null(strstr(t->commands, "AT+CTZU=1;"));
  assert_non_null(strstr(t->commands, "AT+CSDVC=1;"));

  /* The bands were the description's; the mode was automatic: LTE only */

  assert_null(strstr(t->commands, "AT+CNBP=0x"));
  assert_non_null(strstr(t->commands, "AT+CNMP=38;"));

  /* The network's time, as the message came; no clock read, the modem
   * started here
   */

  assert_null(strstr(t->commands, "AT+CCLK?;"));

  assert_int_equal(t->times_seen, 1);
  assert_int_equal(t->time.utc, T_UTC);
  assert_true(t->time.has_offset);
  assert_int_equal(t->time.offset, 3600);
  assert_int_equal(t->time.uncertainty, 1000);
  assert_int_equal(t->time.kind, PNUT_NETWORK_TIME_KIND_MESSAGE);

  /* Down in order: AT+CPOF, the rail after; within the finish time */

  assert_non_null(strstr(t->commands, "AT+CPOF;"));
  assert_false(t->rail);
  assert_false(t->key);
  assert_true(pnut_now() - t->stop_at < 5000);

  /* The last state goes out as the loop ends: read it in the program */

  assert_int_equal(t->tel.state.modem, PNUT_TELEPHONY_INFO_MODEM_OFF);

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_left_on
 *
 * Description:
 *   A modem found running at start, in a multiplexer a program left: closed
 *   down blindly, asked in plain AT, and taken as it is; without a SIM, it
 *   goes off.
 *
 ****************************************************************************/

static void test_telephony_left_on(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->rail   = true;
  t->on     = true;
  t->mux    = true;
  t->no_sim = true;
  assert_int_equal(tel_test_run(t), 0);

  assert_true(t->kicks >= 1);
  assert_true(strncmp(t->commands, "AT;", 3) == 0);
  assert_non_null(strstr(t->commands, "AT+CPIN?;"));
  assert_non_null(strstr(t->commands, "AT+CPOF;"));
  assert_int_equal(t->info.reason, PNUT_TELEPHONY_INFO_REASON_NO_SIM);
  assert_false(t->rail);

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_airplane
 *
 * Description:
 *   Powered up in airplane mode, by a modem that starts off the air and
 *   goes on once its SIM is ready, as the A7682E does: airplane mode is
 *   given again, and the modem ends off the air.
 *
 ****************************************************************************/

static void test_telephony_airplane(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  FAR const char *ready;

  t->airplane = true;
  t->sim_air  = true;
  assert_int_equal(tel_test_run(t), 0);

  ready = strstr(t->commands, "AT+CPIN?;");
  assert_non_null(ready);
  assert_non_null(strstr(ready, "AT+CFUN=4;"));
  assert_int_equal(t->cfun, 4);
  assert_false(t->was_on);
  assert_int_equal(t->times_seen, 0);

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_airplane_backstop
 *
 * Description:
 *   In airplane mode, a modem that goes back on the air by itself, out of
 *   coverage, reports only that it is not registered: its state is read,
 *   and airplane mode given again.  One that stays on the air whatever it
 *   is told is told again once a minute at most, not at each refresh.
 *
 ****************************************************************************/

static void test_telephony_airplane_backstop(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->airplane = true;
  t->air_flip = true;
  assert_int_equal(tel_test_run(t), 0);

  assert_true(t->flipped);
  assert_int_equal(t->air_given, 1);
  assert_int_equal(t->cfun, 4);
  tel_test_free(t);

  t = tel_test_new();
  t->airplane     = true;
  t->air_flip     = true;
  t->air_stubborn = true;
  assert_int_equal(tel_test_run(t), 0);

  assert_true(t->flipped);
  assert_int_equal(t->air_given, 1);
  assert_int_equal(t->cfun, 1);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_clock_before
 *
 * Description:
 *   A modem found running, whose network sent its time before this start
 *   and does not again: its clock is read once, as the modem's, the
 *   network's time from an unknown time before.
 *
 ****************************************************************************/

static void test_telephony_clock_before(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->rail  = true;
  t->on    = true;
  t->mux   = true;
  t->timed = true;                /* Sent before: not again */
  assert_int_equal(tel_test_run(t), 0);

  assert_true(t->was_on);
  assert_non_null(strstr(t->commands, "AT+CCLK?;"));
  assert_int_equal(t->times_seen, 1);
  assert_int_equal(t->time.utc, T_UTC);
  assert_true(t->time.has_offset);
  assert_int_equal(t->time.offset, 3600);
  assert_false(t->time.dst);
  assert_int_equal(t->time.uncertainty, 60000);
  assert_int_equal(t->time.kind, PNUT_NETWORK_TIME_KIND_MODEM_CLOCK);

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_clock_unset
 *
 * Description:
 *   A modem found running whose clock is in +00, as the A7682E's is until
 *   the network sends its time: read, and left aside.
 *
 ****************************************************************************/

static void test_telephony_clock_unset(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->rail  = true;
  t->on    = true;
  t->mux   = true;
  t->timed = true;
  t->clock = "+CCLK: \"26/10/30,13:34:56+00\"";
  assert_int_equal(tel_test_run(t), 0);

  assert_true(t->was_on);
  assert_non_null(strstr(t->commands, "AT+CCLK?;"));
  assert_int_equal(t->times_seen, 0);

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_slow
 *
 * Description:
 *   A setting left unanswered is a failed one: the settings go on, and the
 *   modem comes up.
 *
 ****************************************************************************/

static void test_telephony_slow(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->ignore = "AT+CFGRI=1";
  assert_int_equal(tel_test_run(t), 0);
  assert_true(t->was_on);
  assert_null(t->ignore);
  assert_non_null(strstr(t->commands, "AT+CFGRI=1;AT+CSCLK=0;"));
  assert_true(t->off_seen);

  tel_test_free(t);
}

/* A conversation's newest page, read from Messages' store */

static void tel_test_page(FAR struct store_s *store, FAR const char *peer,
                          FAR pnut_messages_page_t *page)
{
  FAR struct store_read_s *r = calloc(1, sizeof(*r));
  FAR struct store_conv_s *conv;
  bool more;

  assert_non_null(r);
  conv = store_find_peer(store, "sms", peer);
  assert_non_null(conv);
  assert_int_equal(store_plan_page(store, conv->id, 0, r, &more), 0);
  store_read_run(r);
  assert_int_equal(r->ret, 0);
  memset(page, 0, sizeof(*page));
  assert_int_equal(store_page(store, r, page), 0);
  free(r);
}

/****************************************************************************
 * Name: test_telephony_sms
 *
 * Description:
 *   The modem's memory read through once Messages has sms registered: a
 *   whole SMS delivered, and a copy of it stored once; a long one's two
 *   parts joined; a status report and 8-bit data deleted unread; one
 *   that does not decode kept; then one announced as it arrives.  Each
 *   delivered one's slots deleted once Messages answered.
 *
 ****************************************************************************/

static void test_telephony_sms(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  FAR pnut_messages_page_t *page = calloc(1, sizeof(*page));
  struct store_s store;
  int i;

  assert_non_null(page);
  t->sms        = true;
  t->sms_total  = 10;
  t->slots[0]   = T_HELLO;
  t->slots[1]   = T_LONG1;
  t->slots[2]   = T_STATUS;
  t->slots[3]   = T_DATA;
  t->slots[4]   = T_ZIPPED;
  t->slots[5]   = T_LONG2;
  t->slots[6]   = T_HELLO;
  t->cmti_after = 6;
  t->cmti_slot  = 7;
  t->cmti_pdu   = T_UCS2;
  t->expect_deletes = 7;
  assert_int_equal(tel_test_run(t), 0);

  assert_non_null(strstr(t->commands, "AT+CPMS=\"ME\",\"ME\",\"ME\";"));
  for (i = 0; i < t->sms_total; i++)
    {
      if (i == 4)
        {
          assert_non_null(t->slots[i]);
        }
      else
        {
          assert_null(t->slots[i]);
        }
    }

  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  assert_int_equal(store.nconvs, 2);
  assert_int_equal(store_unread(&store), 3);

  tel_test_page(&store, "27838890001", page);
  assert_int_equal(page->messages_count, 1);
  assert_string_equal(page->messages[0].text, "hellohello");
  assert_false(page->messages[0].out);
  assert_true(page->messages[0].sent != 0);

  tel_test_page(&store, "+48123456789", page);
  assert_int_equal(page->messages_count, 2);
  assert_string_equal(page->messages[0].text, "ąę");
  assert_string_equal(page->messages[1].text, "hihi");

  store_free(&store);
  free(page);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_long
 *
 * Description:
 *   A long SMS of 24 UCS-2 parts, 1608 characters: more than a message
 *   holds, so delivered as two, in order, and its 24 slots deleted.
 *
 ****************************************************************************/

static void test_telephony_sms_long(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  FAR pnut_messages_page_t *page = calloc(1, sizeof(*page));
  static char parts[24][2 * 170];
  struct store_s store;
  size_t n;
  int i;
  int j;

  assert_non_null(page);
  for (i = 0; i < 24; i++)
    {
      n = snprintf(parts[i], sizeof(parts[i]), "00440B918421436587F90008"
                   T_SCTS "%02X05000355%02X%02X", 6 + 2 * 67, 24, i + 1);
      for (j = 0; j < 67; j++)
        {
          n += snprintf(parts[i] + n, sizeof(parts[i]) - n, "0061");
        }

      assert_true(n < sizeof(parts[i]));
      t->slots[i] = parts[i];
    }

  t->sms        = true;
  t->sms_total  = 32;
  t->expect_deletes = 24;
  assert_int_equal(tel_test_run(t), 0);
  for (i = 0; i < 24; i++)
    {
      assert_null(t->slots[i]);
    }

  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  tel_test_page(&store, "+48123456789", page);
  assert_int_equal(page->messages_count, 2);
  assert_int_equal(strlen(page->messages[1].text), 1530);
  assert_int_equal(strlen(page->messages[0].text), 24 * 67 - 1530);
  assert_int_equal(page->messages[0].text[0], 'a');

  store_free(&store);
  free(page);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_scan
 *
 * Description:
 *   Two SMS counted at start, in slots 0 and 5; the first part of a long
 *   one stored in slot 1 while the memory is read through: the scan still
 *   reaches slot 5, and the part waits for the rest.  Stored in slot 0,
 *   behind the scan, it counts all the same.
 *
 ****************************************************************************/

static void test_telephony_sms_scan(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->sms        = true;
  t->sms_total  = 10;
  t->slots[0]   = T_HELLO;
  t->slots[5]   = T_UCS2;
  t->cmti_after = 1;
  t->cmti_slot  = 1;
  t->cmti_pdu   = T_LONG1;
  t->expect_deletes = 2;
  assert_int_equal(tel_test_run(t), 0);

  assert_null(t->slots[0]);
  assert_null(t->slots[5]);
  assert_non_null(t->slots[1]);
  assert_null(strstr(t->commands, "AT+CMGD=1;"));
  tel_test_free(t);

  /* One stored behind the scan, in the slot just emptied: read from its
   * announcement, and counted, so the scan reads no further than it must
   */

  t = tel_test_new();
  t->sms        = true;
  t->sms_total  = 10;
  t->slots[0]   = T_HELLO;
  t->slots[5]   = T_UCS2;
  t->cmti_after = 1;
  t->cmti_slot  = 0;
  t->cmti_pdu   = T_LONG1;
  t->expect_deletes = 2;
  assert_int_equal(tel_test_run(t), 0);

  assert_non_null(t->slots[0]);
  assert_null(t->slots[5]);
  assert_null(strstr(t->commands, "AT+CMGR=6;"));

  tel_test_free(t);
}

/* A message queued in Messages' store before the run */

static void tel_test_queue(FAR struct tel_test_s *t, FAR const char *peer,
                           FAR const char *text)
{
  FAR struct store_write_s *w = calloc(1, sizeof(*w));
  FAR pnut_messages_message_record_t *m = calloc(1, sizeof(*m));
  struct store_s store;

  assert_non_null(w);
  assert_non_null(m);
  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  m->out    = true;
  m->status = PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
  strlcpy(m->text, text, sizeof(m->text));
  assert_int_equal(store_plan_message(&store, "sms", peer, NULL, NULL, m,
                                      w), 0);
  store_write_run(w);
  assert_int_equal(w->ret, 0);
  assert_int_equal(store_commit(&store, w), 0);
  store_free(&store);
  free(m);
  free(w);
}

/****************************************************************************
 * Name: test_telephony_sms_send
 *
 * Description:
 *   Messages' queue taken once the modem has the network: a message of
 *   one part and one of two sent, each part after the modem's prompt,
 *   and both reported sent.  Messages told so: sms waits until the network
 *   is there, then is ready; described with its limit in parts, which
 *   refuses no text Messages takes.
 *
 ****************************************************************************/

static void test_telephony_sms_send(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  FAR pnut_messages_page_t *page = calloc(1, sizeof(*page));
  char worst[STORE_TEXT_MAX + 1];
  char longer[201];
  struct store_s store;

  assert_non_null(page);
  memset(longer, 'a', 200);
  longer[200] = '\0';
  tel_test_queue(t, "+48123456789", "hello there");
  tel_test_queue(t, "+48123456789", longer);

  t->sms         = true;
  t->sms_total   = 10;
  t->expect_cmgs = 3;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cmgs, 3);
  assert_non_null(strstr(t->commands, "AT+CMGS="));
  assert_int_equal(strncmp(t->states, "wr", 2), 0);
  assert_string_equal(t->sms_way.label, "SMS");
  assert_true(t->sms_way.has_direct);
  assert_false(t->sms_way.has_group);
  assert_false(t->sms_way.clean);  /* An SMS takes any text */
  assert_int_equal(t->sms_way.direct.unit,
                   PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS);
  memset(worst, 'y', 1528);
  strcpy(worst + 1528, "\xc4\x85");
  assert_false(messages_over(&t->sms_way.direct, worst));

  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  tel_test_page(&store, "+48123456789", page);
  assert_int_equal(page->messages_count, 2);
  assert_int_equal(page->messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT);
  assert_int_equal(page->messages[1].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_SENT);

  store_free(&store);
  free(page);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_told
 *
 * Description:
 *   Messages takes that sms waits, but its answer is lost, and the network
 *   is back before Telephony tells it again: Telephony does not know what
 *   Messages has, and tells it anew, ready.  Messages does not take that
 *   it is ready: told again, though nothing changed.
 *
 ****************************************************************************/

static void test_telephony_sms_told(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->sms           = true;
  t->sms_total     = 10;
  t->lose_told     = true;
  t->expect_states = "wrwr";
  g_told           = t;
  assert_int_equal(tel_test_run(t), 0);
  tel_test_free(t);

  t = tel_test_new();
  t->sms           = true;
  t->sms_total     = 10;
  t->refuse_told   = true;
  t->expect_states = "wr";
  g_told           = t;
  assert_int_equal(tel_test_run(t), 0);
  g_told           = NULL;
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_send_fail
 *
 * Description:
 *   A part the network refuses: the message reported failed, with the
 *   modem's word for why.
 *
 ****************************************************************************/

static void test_telephony_sms_send_fail(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  FAR pnut_messages_page_t *page = calloc(1, sizeof(*page));
  struct store_s store;

  assert_non_null(page);
  tel_test_queue(t, "+48123456789", "will fail");
  t->sms         = true;
  t->sms_total   = 10;
  t->cmgs_fail   = true;
  t->expect_cmgs = 1;
  assert_int_equal(tel_test_run(t), 0);

  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  tel_test_page(&store, "+48123456789", page);
  assert_int_equal(page->messages[0].status,
                   PNUT_MESSAGES_MESSAGE_STATUS_FAILED);
  assert_string_equal(page->messages[0].reason, "+CMS ERROR: 500");

  store_free(&store);
  free(page);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_undeleted
 *
 * Description:
 *   A delete the modem refuses, for a status report and for a delivered
 *   SMS: each tried again when the memory is read through at the tick,
 *   the SMS stored once.
 *
 ****************************************************************************/

static void test_telephony_sms_undeleted(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  struct store_s store;

  t->sms        = true;
  t->sms_total  = 10;
  t->slots[0]   = T_STATUS;
  t->slots[1]   = T_HELLO;
  t->cmgd_fail  = 2;
  t->expect_deletes = 2;
  assert_int_equal(tel_test_run(t), 0);
  assert_null(t->slots[0]);
  assert_null(t->slots[1]);

  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  assert_int_equal(store_unread(&store), 1);
  store_free(&store);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_sim
 *
 * Description:
 *   SMS left in the SIM's memory, a long one among them, each part twice:
 *   read from there first, delivered, the copies dropped, the SIM emptied;
 *   then the modem's own read as ever.
 *
 ****************************************************************************/

static void test_telephony_sms_sim(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();
  FAR pnut_messages_page_t *page = calloc(1, sizeof(*page));
  struct store_s store;
  FAR const char *sim;
  FAR const char *me;
  int i;

  assert_non_null(page);
  t->sms            = true;
  t->sms_total      = 10;
  t->slots[2]       = T_UCS2;
  t->sim_slots[1]   = T_LONG2;    /* As a SIM seen holds them: each twice */
  t->sim_slots[2]   = T_LONG2;
  t->sim_slots[3]   = T_LONG1;
  t->sim_slots[4]   = T_LONG1;
  t->sim_slots[5]   = T_HELLO;
  t->expect_deletes = 6;
  assert_int_equal(tel_test_run(t), 0);

  sim = strstr(t->commands, "AT+CPMS=\"SM\",\"SM\",\"ME\";");
  assert_non_null(sim);
  me = strstr(sim, "AT+CPMS=\"ME\",\"ME\",\"ME\";");
  assert_non_null(me);
  for (i = 0; i < 32; i++)
    {
      assert_null(t->sim_slots[i]);
    }

  assert_null(t->slots[2]);

  /* Two conversations: the long message once, the short one, the UCS2 */

  store_init(&store, t->store, 64 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  assert_int_equal(store.nconvs, 2);
  i = store.convs[0].nmsgs + store.convs[1].nmsgs;
  assert_int_equal(i, 3);
  store_free(&store);

  free(page);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_sms_full
 *
 * Description:
 *   Messages' store full of unread messages, which never go to make room:
 *   the first SMS goes in, the next is refused and stays in the modem,
 *   read and offered again at each tick, never deleted.
 *
 ****************************************************************************/

static void test_telephony_sms_full(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->sms        = true;
  t->sms_limit  = 1;
  t->sms_total  = 10;
  t->slots[0]   = T_HELLO;
  t->slots[1]   = T_UCS2;
  t->expect_deletes = 1;
  assert_int_equal(tel_test_run(t), 0);

  assert_null(t->slots[0]);
  assert_non_null(t->slots[1]);
  assert_int_equal(t->deletes, 1);
  assert_null(strstr(t->commands, "AT+CMGD=1;"));

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data
 *
 * Description:
 *   Mobile data wanted: once the modem is registered, channel 2 answers
 *   "AT" and dials; the AT channel's commands wait until CONNECT; the link
 *   starts on a raw pseudo-terminal and comes up; a PPP frame goes each
 *   way, whole; data off stops the link and hangs the call up (the probe
 *   gave DTR that meaning, AT&D2); data on again dials again.
 *
 ****************************************************************************/

static void test_telephony_data(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->dials, 2);
  assert_int_equal(t->at_during_dial, 0);
  assert_true(t->at_after_dial > 0);
  assert_int_equal(t->link_starts, 2);
  assert_true(t->link_stops >= 1);
  assert_true(t->hangups >= 1);
  assert_true(t->hung_up);
  assert_int_equal(t->escapes, 0);
  assert_int_equal(t->fm_len, 11);
  assert_memory_equal(t->from_modem, "\x7e\xff\x03he\rl\nlo\x7e", 11);
  assert_int_equal(t->tm_len, 11);
  assert_memory_equal(t->to_modem, "\x7e\xff\x03wo\rr\nld\x7e", 11);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_wifi
 *
 * Description:
 *   Mobile data up while Wi-Fi carries the traffic: kept when Wi-Fi goes
 *   within the hold; after it, standby, the call hung up, the setting
 *   still on; dialled again once Wi-Fi goes.
 *
 ****************************************************************************/

static void test_telephony_data_wifi(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data      = true;
  t->data_wifi = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->wifi_step, 5);
  assert_int_equal(t->dials, 2);
  assert_int_equal(t->link_starts, 2);
  assert_true(t->hangups >= 1);
  assert_true(t->tel.data.want);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_escape
 *
 * Description:
 *   A call left in data mode on channel 2 (a modem that ignored DTR): the
 *   probes go unanswered, so "+++" takes the channel out of data mode and
 *   ATH&D2 hangs up; then it dials, and data comes up.
 *
 ****************************************************************************/

static void test_telephony_data_escape(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data           = true;
  t->data_left_on   = true;
  t->data_connected = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->escapes, 1);
  assert_true(t->d2);
  assert_int_equal(t->dials, 1);
  assert_int_equal(t->link_starts, 1);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_apn
 *
 * Description:
 *   An access point's name: AT+CGDCONT on the AT channel before the dial.
 *   One with a character an operator's name has not: no command, no dial,
 *   a failure.
 *
 ****************************************************************************/

static void test_telephony_data_apn(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data      = true;
  t->data_once = true;
  t->apn       = "inter.net-1";
  assert_int_equal(tel_test_run(t), 0);
  assert_non_null(strstr(t->commands,
                         "AT+CGDCONT=1,\"IP\",\"inter.net-1\";"));
  assert_int_equal(t->dials, 1);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
  tel_test_free(t);

  t = tel_test_new();
  t->data = true;
  t->apn  = "bad\",\"x";
  assert_int_equal(tel_test_run(t), 0);
  assert_null(strstr(t->commands, "CGDCONT"));
  assert_int_equal(t->dials, 0);
  assert_int_equal(t->tel.data.fails, 1);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_clip
 *
 * Description:
 *   The caller's number asked for again as the SIM's phone book is read
 *   (PB DONE) while channel 2 dials: AT+CLIP=1 waits for CONNECT, and
 *   the dial is not given up, since no call waits for it.
 *
 ****************************************************************************/

static void test_telephony_data_clip(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data      = true;
  t->data_once = true;
  t->clip_late = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_true(t->pb_done);
  assert_int_equal(t->clips, 2);
  assert_int_equal(t->dials, 1);
  assert_int_equal(t->hangups, 0);
  assert_int_equal(t->tel.data.fails, 0);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_fail
 *
 * Description:
 *   A dial the network refuses (NO CARRIER): hung up, no link started,
 *   and "connecting" while it waits to try again.  The program then
 *   stops while data waits: the modem's power-down starts no attempt on
 *   the way (it once did, the state still saying "on" while data reset).
 *
 ****************************************************************************/

static void test_telephony_data_fail(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data      = true;
  t->data_fail = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->dials, 1);
  assert_int_equal(t->hangups, 1);
  assert_int_equal(t->link_starts, 0);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_CONNECTING);
  assert_int_equal(t->probes2, 1);
  assert_int_equal(t->tel.data.fails, 1);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_stop
 *
 * Description:
 *   The program asked to stop while data is up: the link is stopped, and
 *   the modem powered down as ever.
 *
 ****************************************************************************/

static void test_telephony_data_stop(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->data         = true;
  t->data_stop_up = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->data_at_stop, PNUT_TELEPHONY_INFO_DATA_DATA_ON);
  assert_int_equal(t->link_starts, 1);
  assert_int_equal(t->link_stops, 1);
  assert_int_equal(t->hangups, 0);
  assert_true(t->off_seen);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_no_channels
 *
 * Description:
 *   A modem that takes AT+CMUX and opens no channel: tried three times,
 *   then powered down in order, out of the multiplexer first, so that
 *   AT+CPOF reaches it; its rail cut only once it has shut down.
 *
 ****************************************************************************/

static void test_telephony_no_channels(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->no_ua = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_true(t->kicks >= 1);
  assert_non_null(strstr(t->commands, "AT+CMUX=0,0,5,127;AT+CPOF;"));
  assert_int_equal(t->rails_off, 1);
  assert_true(t->off_seen);

  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_calls
 *
 * Description:
 *   Calls through the interface (RFC 0030, step 3), the caller told by a
 *   fake Service states: refused to a stranger; CallInfo alone to the data
 *   program (Contacts); a code refused.  The Phone app dials: ringing
 *   there, answered there, muted, tones, hung up here, unmuted after.  A
 *   call ringing here, answered by the system UI, ended there; one
 *   withheld, missed.  A call under way as airplane mode comes on: LOST.
 *
 ****************************************************************************/

static void test_telephony_calls(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->calls = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 20);
  assert_non_null(strstr(t->commands, "AT+CLIP=1;"));
  assert_non_null(strstr(t->commands, "ATA;"));
  assert_non_null(strstr(t->commands, "AT+CHUP;"));
  assert_null(strstr(t->commands, "ATD5550111;ATH"));
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_call_audio
 *
 * Description:
 *   A call's audio: the voice device given at setup, and again once its
 *   setting changes; dialled, the modem's gain from the call volume, the
 *   speaker asked of Audio once it is up, refused once and asked again,
 *   the chip held awake; the volume changed mid-call, the gain follows,
 *   and not once the call is over; the speaker given back, refused once
 *   and asked again, the chip let sleep at the end, and at the end of a
 *   ringing call lost to airplane mode.
 *
 ****************************************************************************/

static void test_telephony_call_audio(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->calls      = true;
  t->call_audio = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 8);
  assert_int_equal(t->tel.awake, -1);
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_hold
 *
 * Description:
 *   Hold, the system UI's alone: refused before the call is answered,
 *   denied to the Phone app and to the shell, refused (WAITING) with no
 *   AT+CHLD=2 when the list it reads first shows a second call waiting;
 *   the system UI's holds and resumes the call (AT+CLCC, then AT+CHLD=2),
 *   the call topic saying so as the modem lists it.  The shell answers
 *   and hangs up the call under way (id 0), as its `telephony answer` and
 *   `telephony hangup` do.
 *
 ****************************************************************************/

static void test_telephony_hold(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->calls = true;
  t->hold  = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 11);
  assert_non_null(strstr(t->commands, "ATA;"));
  assert_non_null(strstr(t->commands, "AT+CLCC;AT+CHLD=2;AT+CLCC;"));
  assert_non_null(strstr(t->commands, "AT+CHUP;"));
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_emergency
 *
 * Description:
 *   An emergency number reaches the modem whatever the state: the SIM
 *   needing its PIN, not registered, in airplane mode.  Telephony refuses
 *   nothing; the modem, off the air, refuses the call, which ends FAILED.
 *
 ****************************************************************************/

static void test_telephony_emergency(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->calls     = true;
  t->emergency = true;
  t->airplane  = true;
  t->sim_pin   = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 4);
  assert_null(strstr(t->commands, "AT+CPIN="));
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_data_call
 *
 * Description:
 *   A call needs the AT channel, which mobile data's dial holds until
 *   CONNECT: the Phone app dials while channel 2 dials, CONNECT slow.  The
 *   data dial is given up at once, channel 2 hung up before anything goes
 *   on the AT channel, with no failure counted; ATD reaches the modem
 *   within a moment.  No data dial while the call is under way; one once
 *   it ended, and data comes up.  Data wanted while a call rings here:
 *   no dial until the call is declined.
 *
 ****************************************************************************/

static void test_telephony_data_call(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->calls      = true;
  t->data       = true;
  t->data_call  = true;
  t->connect_ms = 10000;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 8);
  assert_int_equal(t->dials, 2);
  assert_int_equal(t->link_starts, 1);
  tel_test_free(t);

  t = tel_test_new();
  t->calls      = true;
  t->data       = true;
  t->data_call  = true;
  t->data_later = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 8);
  assert_int_equal(t->dials, 1);
  assert_int_equal(t->link_starts, 1);
  assert_non_null(strstr(t->commands, "AT+CHUP;"));
  tel_test_free(t);
}

/****************************************************************************
 * Name: test_telephony_command_reads
 *
 * Description:
 *   What the Command request lets through (RFC 0030): only lines that
 *   read, in either case.  A dial, an answer, a hang-up, a tone, an SMS,
 *   a stored setting, a second command joined to a read, a space, the
 *   network scan, a set form, the identities and the network's
 *   supplementary services in any form, and a malformed name are
 *   refused.
 *
 ****************************************************************************/

static void test_telephony_command_reads(void **state)
{
  static const char * const reads[] =
  {
    "AT", "ATI", "at", "AT+CSQ", "AT+CREG?", "at+cpms?", "AT+CNBP?",
    "AT+CPSI?", "AT+CLCC", "AT+CEER", "AT+CGMR", "AT+COPS?", "AT+CMGF=?",
    "AT+SPIC", "AT+CEN?"
  };

  static const char * const refused[] =
  {
    "ATD112;", "ATD*99***1#", "ATA", "ATH", "ATS0=1", "ATS0?", "ATZ",
    "AT&F", "AT+CHUP", "AT+CHLD=2", "AT+VTS=1", "AT+CMGS=20", "AT+CMSS=1",
    "AT+CMGD=1", "AT+CPOF", "AT+CFUN=0", "AT+CNMP=13", "AT+CNBP=0x80,0x0",
    "AT+ICF=3,0", "AT+CSQ;D112;", "AT D112;", "AT+CSQ ", "AT+COPS=?",
    "AT+CPIN=\"1234\"", "AT+CREG?;+CSQ", "AT+CLCK=\"SC\",2",
    "AT+CCWA=1,2", "AT+CGSN", "AT+CIMI", "AT+CREG??", "AT+=?", "AT+C?",
    "AT+ABCDEFGHIJKLMNOPQ?", "ati0", "ATIA", "atd112;", "at+cops=?",
    "AT+CGSN?", "AT+CGSN=?", "AT+SIMEI?", "AT+SIMEI", "at+cimi?",
    "AT+CNUM?", "AT+ICCID?", "AT+ICCID", "AT+CICCID?", "AT+CCID?",
    "AT+CLIR?", "AT+CLIP?", "AT+COLP?", "AT+COLR?", "AT+CUSD?",
    "AT+CLCK=?", "AT+CLCK?"
  };

  size_t i;

  for (i = 0; i < sizeof(reads) / sizeof(reads[0]); i++)
    {
      if (!tel_command_reads(reads[i]))
        {
          fail_msg("refused, but it reads: %s", reads[i]);
        }
    }

  for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
    {
      if (tel_command_reads(refused[i]))
        {
          fail_msg("let through: %s", refused[i]);
        }
    }

  /* The longest name passes, one more does not */

  assert_true(tel_command_reads("AT+ABCDEFGHIJKLMNOP?"));
}

/****************************************************************************
 * Name: test_telephony_command_refused
 *
 * Description:
 *   Through the service, from the developer's shell: "AT+CSQ;D112;", "A"
 *   and "D112;" (ATA and ATD112; once the AT is added), "atd112;",
 *   "at+cops=?", an identity (AT+CGSN?), a control character and a line
 *   too long are refused INVALID, with the modem up, and never reach it;
 *   "at+cgmr" does, and its answer comes back.
 *
 ****************************************************************************/

static void test_telephony_command_refused(void **state)
{
  FAR struct tel_test_s *t = tel_test_new();

  t->calls   = true;
  t->command = true;
  assert_int_equal(tel_test_run(t), 0);
  assert_int_equal(t->cstep, 10);
  tel_test_free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_telephony_life),
    cmocka_unit_test(test_telephony_left_on),
    cmocka_unit_test(test_telephony_airplane),
    cmocka_unit_test(test_telephony_airplane_backstop),
    cmocka_unit_test(test_telephony_clock_before),
    cmocka_unit_test(test_telephony_clock_unset),
    cmocka_unit_test(test_telephony_slow),
    cmocka_unit_test(test_telephony_no_channels),
    cmocka_unit_test(test_telephony_sms),
    cmocka_unit_test(test_telephony_sms_long),
    cmocka_unit_test(test_telephony_sms_sim),
    cmocka_unit_test(test_telephony_sms_full),
    cmocka_unit_test(test_telephony_sms_scan),
    cmocka_unit_test(test_telephony_sms_undeleted),
    cmocka_unit_test(test_telephony_sms_send),
    cmocka_unit_test(test_telephony_sms_told),
    cmocka_unit_test(test_telephony_sms_send_fail),
    cmocka_unit_test(test_telephony_data),
    cmocka_unit_test(test_telephony_data_wifi),
    cmocka_unit_test(test_telephony_data_escape),
    cmocka_unit_test(test_telephony_data_apn),
    cmocka_unit_test(test_telephony_data_fail),
    cmocka_unit_test(test_telephony_data_stop),
    cmocka_unit_test(test_telephony_data_call),
    cmocka_unit_test(test_telephony_data_clip),
    cmocka_unit_test(test_telephony_calls),
    cmocka_unit_test(test_telephony_call_audio),
    cmocka_unit_test(test_telephony_hold),
    cmocka_unit_test(test_telephony_emergency),
    cmocka_unit_test(test_telephony_command_reads),
    cmocka_unit_test(test_telephony_command_refused),
  };

  return cmocka_run_group_tests_name("telephony", tests, NULL, NULL);
}
