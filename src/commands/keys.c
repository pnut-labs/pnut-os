/****************************************************************************
 * pnut-os/src/commands/keys.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* keys: keys pressed from the shell, for developers (RFC 0027, Testing).
 * They are written to the shell's virtual keyboard, the uinput keyboard
 * (CONFIG_PNUT_UI_KEYS_DEVICE), one event at a time as it takes them; the
 * function keys too (F1 to F3 from any keyboard are the function keys).
 * Input marks every key from it as the shell's: the Phone and Messages
 * apps take no such key for the owner's, to call or to send, nor does the
 * SIM PIN screen to send a code.  The real keyboards and the touch screen
 * take no writes.  The shell's own commands are apart, on purpose:
 * telephony pin and puk hand the SIM a code, and messages send sends an
 * SMS, typed by a developer.
 *
 *   keys <key>...
 *
 * A key: one character (w, q, 1...); enter, bs, space, find, f1, f2, f3;
 * a chord, alt+<key>, shift+<key> or find+<key>; either held 0.6 s with
 * hold+ before it (hold+alt+bs: Home, RFC 0037); or "text <word>", which
 * types the word's characters.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nuttx/input/kbd_codec.h>
#include <nuttx/input/keyboard.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define KEYS_PAUSE   20000        /* Between keys, in us */
#define KEYS_HOLD    600000       /* A key held, in us */

#ifdef CONFIG_PNUT_UI_KEYS_DEVICE

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The keys named, and their codes */

static FAR const char * const g_keys_names[] =
{
  "enter", "bs", "find", "f1", "f2", "f3"
};

static const uint32_t g_keys_codes[] =
{
  KEYCODE_ENTER, KEYCODE_BACKDEL, KEYCODE_FIND, KEYCODE_F1, KEYCODE_F2,
  KEYCODE_F3
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void keys_add(FAR struct keyboard_event_s *ev, FAR int *n,
                     uint32_t type, uint32_t code)
{
  ev[*n].type = type;
  ev[*n].code = code;
  (*n)++;
}

/* A key, without its chord: its press, and with release its release */

static int keys_one(FAR const char *key, FAR struct keyboard_event_s *ev,
                    FAR int *n, bool release)
{
  size_t i;

  if (strcmp(key, "space") == 0)
    {
      keys_add(ev, n, release ? KEYBOARD_RELEASE : KEYBOARD_PRESS, ' ');
      return 0;
    }

  for (i = 0; i < sizeof(g_keys_names) / sizeof(g_keys_names[0]); i++)
    {
      if (strcmp(key, g_keys_names[i]) == 0)
        {
          keys_add(ev, n, release ? KEYBOARD_SPECREL : KEYBOARD_SPECPRESS,
                   g_keys_codes[i]);
          return 0;
        }
    }

  if (strlen(key) == 1 && (unsigned char)key[0] >= 0x20)
    {
      keys_add(ev, n, release ? KEYBOARD_RELEASE : KEYBOARD_PRESS,
               (unsigned char)key[0]);
      return 0;
    }

  return -EINVAL;
}

/* A key's events, one write each (the uinput keyboard takes one event at
 * a time), then the pause between keys
 */

static int keys_write(int fd, FAR const struct keyboard_event_s *ev, int n)
{
  ssize_t ret;
  int i;

  for (i = 0; i < n; i++)
    {
      ret = write(fd, &ev[i], sizeof(ev[i]));
      if (ret != sizeof(ev[i]))
        {
          return ret < 0 ? -errno : -EIO;
        }
    }

  usleep(KEYS_PAUSE);
  return 0;
}

/* A key or a chord, pressed and released; held KEYS_HOLD first after
 * hold+
 */

static int keys_press(int fd, FAR const char *arg)
{
  struct keyboard_event_s ev[4];
  FAR const char *plus;
  uint32_t mod = 0;
  bool hold = false;
  int ret;
  int n = 0;

  if (strncmp(arg, "hold+", 5) == 0 && arg[5] != '\0')
    {
      hold = true;
      arg += 5;
    }

  plus = strchr(arg, '+');
  if (plus != NULL && plus != arg && plus[1] != '\0')
    {
      if (strncmp(arg, "alt+", 4) == 0)
        {
          mod = KEYCODE_LALT;
        }
      else if (strncmp(arg, "shift+", 6) == 0)
        {
          mod = KEYCODE_LSHIFT;
        }
      else if (strncmp(arg, "find+", 5) == 0)
        {
          mod = KEYCODE_FIND;
        }
      else
        {
          return -EINVAL;
        }

      arg = plus + 1;
      keys_add(ev, &n, KEYBOARD_SPECPRESS, mod);
    }

  if (keys_one(arg, ev, &n, false) < 0)
    {
      return -EINVAL;
    }

  if (hold)
    {
      ret = keys_write(fd, ev, n);
      if (ret < 0)
        {
          return ret;
        }

      usleep(KEYS_HOLD);
      n = 0;
    }

  if (keys_one(arg, ev, &n, true) < 0)
    {
      return -EINVAL;
    }

  if (mod != 0)
    {
      keys_add(ev, &n, KEYBOARD_SPECREL, mod);
    }

  return keys_write(fd, ev, n);
}

static int keys_text(int fd, FAR const char *text)
{
  struct keyboard_event_s ev[2];
  int ret = 0;
  int n;

  for (; *text != '\0' && ret == 0; text++)
    {
      n = 0;
      keys_add(ev, &n, KEYBOARD_PRESS, (unsigned char)*text);
      keys_add(ev, &n, KEYBOARD_RELEASE, (unsigned char)*text);
      ret = keys_write(fd, ev, n);
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  FAR const char *device = CONFIG_PNUT_UI_KEYS_DEVICE;
  int ret = 0;
  int fd;
  int i = 1;

  if (argc < 2)
    {
      fprintf(stderr, "usage: keys <key>...\n"
              "  a character; enter bs space find f1 f2 f3;\n"
              "  alt+<key> shift+<key> find+<key>; hold+<either>;\n"
              "  text <word>\n");
      return EXIT_FAILURE;
    }

  fd = open(device, O_WRONLY | O_CLOEXEC);
  if (fd < 0)
    {
      fprintf(stderr, "keys: %s: %d\n", device, -errno);
      return EXIT_FAILURE;
    }

  for (; i < argc && ret == 0; i++)
    {
      if (strcmp(argv[i], "text") == 0 && i + 1 < argc)
        {
          ret = keys_text(fd, argv[++i]);
        }
      else
        {
          ret = keys_press(fd, argv[i]);
        }

      if (ret == -EINVAL)
        {
          fprintf(stderr, "keys: not a key: %s\n", argv[i]);
        }
      else if (ret < 0)
        {
          fprintf(stderr, "keys: %s: %d\n", device, ret);
        }
    }

  close(fd);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

#else /* CONFIG_PNUT_UI_KEYS_DEVICE */

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* An image without the virtual keyboard: no keys from the shell at all */

int main(int argc, FAR char *argv[])
{
  fprintf(stderr, "keys: no virtual keyboard on this image\n");
  return EXIT_FAILURE;
}

#endif /* CONFIG_PNUT_UI_KEYS_DEVICE */
