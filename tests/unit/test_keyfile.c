/****************************************************************************
 * pnut-os/tests/unit/test_keyfile.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Sealed key files: what is saved is read again and is not in the clear;
 * each byte changed, each length cut, a wrong secret, another purpose and
 * a newer version told from a file that is not there, and none of them
 * written over; a save that fails at each step, on a file system whose
 * rename() removes the old file first too; a device stopped in between; a
 * seal and a save at the same time; memory wiped; and a program's first
 * start and next one, its secret in the real Settings, which a reset of the
 * program's settings leaves there.  The keys and secrets here are made up
 * or random.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef __NuttX__
#  include <malloc.h>
#endif

#include <cmocka.h>

#include <pnut/crypto.h>
#include <pnut/keyfile.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut/test/prefs.settings.h"
#include "settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define COUNT(a)  (sizeof(a) / sizeof((a)[0]))

#define PURPOSE   "org.example.locks keys"
#define MAX       4
#define FILE_MAX  2048

/* Where a key file's version is, and its nonce */

#define AT_VER    4
#define AT_NONCE  12
#define AT_KEYS   36

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A program that keeps its keys in a file, its secret in Settings, as
 * keyfile.h describes it: the settings are the tests' own
 */

/* What a program does once it has read its keys */

enum program_then_e
{
  PROGRAM_NOTHING = 0,
  PROGRAM_CHANGE,                         /* Changes a few settings */
  PROGRAM_RESET                           /* Has them all reset */
};

struct program_s
{
  struct pnut_loop_s *loop;
  struct settings_s settings;
  struct pnut_module_s module;
  struct pnut_test_prefs_s prefs;
  struct pnut_keyfile_s keys;
  char dir[64];
  char path[96];
  char fresh[PNUT_KEYFILE_SECRET_TEXT];   /* Made, for Settings to keep */
  int ret;                                /* The worker's, last */
  int read;                               /* The first read's */
  bool made;                              /* A secret was made */
  bool saving;                            /* From the job's start to its end */
  bool again;                             /* A key changed meanwhile */
  bool saved;
  enum program_then_e then;
  struct pnut_settings_client_s client;   /* For the reset */
  char phrase[33];                        /* An ordinary secret, as read */
  int32_t level;                          /* An ordinary setting */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];
static char g_path[96];
static char g_temp[104];
static char g_secret[PNUT_KEYFILE_SECRET_TEXT];

/* The keys of the tests */

static uint8_t g_long[PNUT_KEY_MAX];
static const uint8_t g_short[16] = "a made-up key 16";

static uint8_t g_file[FILE_MAX];
static uint8_t g_now[FILE_MAX];
static uint8_t g_after[FILE_MAX];

#ifndef __NuttX__

/* What the system's calls do for a test: fail at the write() of this
 * number, from 1, half of it written; fail to sync; fail to rename, with
 * the old file removed or not; find no random bytes
 */

static int g_fail_write;
static bool g_fail_fsync;
static bool g_fail_rename;
static bool g_rename_removes;
static bool g_no_random;

/* Called once in the middle of what another thread could meet there: a
 * write() half done (g_at is ""), or the open() of g_at
 */

static void (*g_inside)(void);
static const char *g_at = "";

/* What happened inside */

static struct pnut_keyfile_s *g_kf;
static pthread_t g_thread;
static atomic_bool g_ended;
static bool g_early;
static int g_ret;

/* The memory given back that still held this */

static const uint8_t *g_watch;
static size_t g_watch_len;
static int g_leaks;

#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#ifndef __NuttX__

ssize_t __real_write(int fd, const void *buf, size_t len);
int __real_open(const char *path, int flags, ...);
int __real_fsync(int fd);
int __real_rename(const char *from, const char *to);
void __real_free(void *p);

ssize_t __wrap_write(int fd, const void *buf, size_t len);
int __wrap_open(const char *path, int flags, ...);
int __wrap_fsync(int fd);
int __wrap_rename(const char *from, const char *to);
void __wrap_free(void *p);

static bool inside(const char *at)
{
  void (*call)(void) = g_inside;

  if (call == NULL || strcmp(at, g_at) != 0)
    {
      return false;
    }

  g_inside = NULL;
  call();
  return true;
}

ssize_t __wrap_write(int fd, const void *buf, size_t len)
{
  size_t half = len / 2;

  if (g_inside != NULL && g_at[0] == '\0' &&
      __real_write(fd, buf, half) == (ssize_t)half)
    {
      inside("");
      return half;
    }

  if (g_fail_write > 0 && --g_fail_write == 0)
    {
      errno = ENOSPC;
      return -1;
    }

  /* While one is to fail, those before it write a part */

  return __real_write(fd, buf, g_fail_write > 0 && len > 1 ? len / 2 : len);
}

int __wrap_open(const char *path, int flags, ...)
{
  mode_t mode = 0;
  va_list ap;

  inside(path);
  if (g_no_random && strcmp(path, "/dev/urandom") == 0)
    {
      errno = ENOENT;
      return -1;
    }

  if ((flags & O_CREAT) != 0)
    {
      va_start(ap, flags);
      mode = va_arg(ap, mode_t);
      va_end(ap);
    }

  return __real_open(path, flags, mode);
}

int __wrap_fsync(int fd)
{
  if (g_fail_fsync)
    {
      errno = EIO;
      return -1;
    }

  return __real_fsync(fd);
}

int __wrap_rename(const char *from, const char *to)
{
  if (g_fail_rename)
    {
      if (g_rename_removes)
        {
          unlink(to);
        }

      errno = EIO;
      return -1;
    }

  return __real_rename(from, to);
}

void __wrap_free(void *p)
{
  if (p != NULL && g_watch != NULL &&
      memmem(p, malloc_usable_size(p), g_watch, g_watch_len) != NULL)
    {
      g_leaks++;
    }

  __real_free(p);
}

#endif /* !__NuttX__ */

static size_t slurp(const char *path, uint8_t *buf)
{
  size_t n;
  FILE *f = fopen(path, "rb");

  assert_non_null(f);
  n = fread(buf, 1, FILE_MAX, f);
  fclose(f);
  assert_true(n < FILE_MAX);
  return n;
}

static void spill(const char *path, const void *buf, size_t len)
{
  FILE *f = fopen(path, "wb");

  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, len, f), len);
  assert_int_equal(fclose(f), 0);
}

static bool there(const char *path)
{
  struct stat st;

  return lstat(path, &st) == 0;
}

static bool holds(const uint8_t *buf, size_t len, const void *what,
                  size_t n)
{
  size_t i;

  for (i = 0; i + n <= len; i++)
    {
      if (memcmp(buf + i, what, n) == 0)
        {
          return true;
        }
    }

  return false;
}

static int setup(void **state)
{
  char *dir;
  size_t i;

  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-keyfile-XXXXXX");
  dir = mkdtemp(g_dir);
  assert_non_null(dir);
  snprintf(g_path, sizeof(g_path), "%s/keys", g_dir);
  snprintf(g_temp, sizeof(g_temp), "%s.new", g_path);
  for (i = 0; i < sizeof(g_long); i++)
    {
      g_long[i] = (uint8_t)(0xa0 + i);
    }

  assert_int_equal(pnut_keyfile_newsecret(g_secret), 0);
  return 0;
}

static int teardown(void **state)
{
  char name[96];

  unlink(g_path);
  unlink(g_temp);
  snprintf(name, sizeof(name), "%s/test.prefs.pb", g_dir);
  unlink(name);
  snprintf(name, sizeof(name), "%s/secrets.key", g_dir);
  unlink(name);
  snprintf(name, sizeof(name), "%s/settings", g_dir);
  unlink(name);
  snprintf(name, sizeof(name), "%s/settings_change", g_dir);
  unlink(name);
  rmdir(g_dir);
  return 0;
}

static void begin(struct pnut_keyfile_s *kf)
{
  assert_int_equal(pnut_keyfile_init(kf, g_path, PURPOSE, MAX), 0);
  assert_int_equal(pnut_keyfile_secret(kf, g_secret), 0);
}

/* What reading the file gives a program just started: its keys, how many,
 * or the error.  After one, the list is empty, it cannot be sealed, and
 * the file is as it was.
 */

static int look(void)
{
  struct pnut_keyfile_s kf;
  bool was = there(g_path);
  size_t len = 0;
  int ret;

  begin(&kf);
  if (was)
    {
      len = slurp(g_path, g_now);
    }

  ret = pnut_keyfile_read(&kf);
  if (ret == 0)
    {
      ret = kf.count;
    }
  else
    {
      assert_int_equal(kf.count, 0);
      assert_int_equal(pnut_keyfile_seal(&kf), ret == -ENOENT ? 0 : -EPERM);
      if (ret != -ENOENT)
        {
          assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
        }

      if (was)
        {
          assert_int_equal(slurp(g_path, g_after), len);
          assert_memory_equal(g_after, g_now, len);
        }
    }

  pnut_keyfile_deinit(&kf);
  return ret;
}

/* A file of two keys saved, and in g_file: its length */

static size_t two_keys(void)
{
  struct pnut_keyfile_s kf;

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_set(&kf, "front door", g_long,
                                    sizeof(g_long)), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "shed", g_short, sizeof(g_short)),
                   0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  return slurp(g_path, g_file);
}

static void test_keyfile_kept(void **state)
{
  const struct pnut_key_s *key;
  struct pnut_keyfile_s kf;
  struct stat st;
  size_t again;
  size_t len;
  size_t i;

  len = two_keys();
  assert_int_equal(len, AT_KEYS + 2 + 10 + 64 + 2 + 4 + 16 + 16);
  assert_false(there(g_temp));
  assert_int_equal(stat(g_path, &st), 0);
#ifndef __NuttX__
  assert_int_equal(st.st_mode & 0777, 0600);
#endif

  /* Nothing of it is in the clear: neither key, nor a name */

  assert_false(holds(g_file, len, g_long, 8));
  assert_false(holds(g_file, len, g_short, 8));
  assert_false(holds(g_file, len, "shed", 4));
  assert_false(holds(g_file, len, "front", 5));

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(kf.count, 2);
  key = pnut_keyfile_find(&kf, "front door");
  assert_ptr_equal(key, &kf.keys[0]);
  assert_int_equal(key->len, sizeof(g_long));
  assert_memory_equal(key->data, g_long, sizeof(g_long));
  key = pnut_keyfile_find(&kf, "shed");
  assert_ptr_equal(key, &kf.keys[1]);
  assert_int_equal(key->len, sizeof(g_short));
  assert_memory_equal(key->data, g_short, sizeof(g_short));
  assert_null(pnut_keyfile_find(&kf, "she"));
  assert_null(pnut_keyfile_find(&kf, ""));

  /* What was decrypted on the way was wiped */

  for (i = 0; i < kf.size; i++)
    {
      assert_int_equal(kf.buf[i], 0);
    }

  /* Sealed again, the same keys have another nonce, and another file */

  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_false(holds(kf.buf, kf.size, g_long, 8));
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  again = slurp(g_path, g_now);
  assert_int_equal(again, len);
  assert_memory_equal(g_now, g_file, AT_NONCE);
  assert_memory_not_equal(g_now + AT_NONCE, g_file + AT_NONCE, 24);
  assert_memory_not_equal(g_now + AT_KEYS, g_file + AT_KEYS, 16);
  assert_int_equal(look(), 2);
}

/* A list of no keys is a file too */

static void test_keyfile_empty(void **state)
{
  struct pnut_keyfile_s kf;

  assert_int_equal(look(), -ENOENT);
  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  assert_int_equal(look(), 0);
}

static void test_keyfile_changed(void **state)
{
  size_t len = two_keys();
  size_t i;
  int bit;

  for (i = 0; i < len; i++)
    {
      for (bit = 0; bit < 8; bit += 7)
        {
          g_file[i] ^= 1 << bit;
          spill(g_path, g_file, len);

          /* A higher version is a newer pnut-os's; there is no lower one */

          assert_int_equal(look(), i == AT_VER && g_file[i] > 1 ?
                                   -ENOTSUP : -EBADMSG);
          g_file[i] ^= 1 << bit;
        }
    }

  spill(g_path, g_file, len);
  assert_int_equal(look(), 2);
}

static void test_keyfile_cut(void **state)
{
  size_t len = two_keys();
  size_t i;

  for (i = 0; i < len; i++)
    {
      spill(g_path, g_file, i);
      assert_int_equal(look(), -EBADMSG);
    }

  /* Longer, by one byte and by more than a list's room */

  memset(g_file + len, 0, sizeof(g_file) - len);
  spill(g_path, g_file, len + 1);
  assert_int_equal(look(), -EBADMSG);
  spill(g_path, g_file, 1000);
  assert_int_equal(look(), -EBADMSG);
}

/* Files of another kind, another secret's, another purpose's */

static void test_keyfile_foreign(void **state)
{
  struct pnut_keyfile_s kf;
  char other[PNUT_KEYFILE_SECRET_TEXT];
  char mine[PNUT_KEYFILE_SECRET_TEXT];
  size_t len;

  memset(g_file, 'x', sizeof(g_file));
  spill(g_path, g_file, 100);
  assert_int_equal(look(), -EBADMSG);
  spill(g_path, g_file, 1500);
  assert_int_equal(look(), -EBADMSG);
  unlink(g_path);

  len = two_keys();
  assert_int_equal(pnut_keyfile_newsecret(other), 0);
  assert_string_not_equal(other, g_secret);
  memcpy(mine, g_secret, sizeof(mine));
  memcpy(g_secret, other, sizeof(g_secret));
  assert_int_equal(look(), -EBADMSG);

  /* No secret: there is a file, which is not no file */

  g_secret[0] = '\0';
  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOKEY);
  assert_int_equal(pnut_keyfile_seal(&kf), -EPERM);

  /* And with it, once it comes */

  assert_int_equal(pnut_keyfile_secret(&kf, mine), 0);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(kf.count, 2);
  pnut_keyfile_deinit(&kf);

  assert_int_equal(pnut_keyfile_init(&kf, g_path, "org.example.other",
                                     MAX), 0);
  assert_int_equal(pnut_keyfile_secret(&kf, mine), 0);
  assert_int_equal(pnut_keyfile_read(&kf), -EBADMSG);
  pnut_keyfile_deinit(&kf);

  /* A folder at its name is an error, not no file */

  memcpy(g_secret, mine, sizeof(g_secret));
  unlink(g_path);
  assert_int_equal(mkdir(g_path, 0700), 0);
  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -EISDIR);
  assert_int_equal(pnut_keyfile_seal(&kf), -EPERM);
  pnut_keyfile_forget(&kf);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), -EISDIR);
  assert_false(there(g_temp));
  pnut_keyfile_deinit(&kf);
  rmdir(g_path);

  /* It opened all along */

  spill(g_path, g_file, len);
  assert_int_equal(look(), 2);
}

/* A file not read, or that did not open, is written over once its keys may
 * be lost, and not before
 */

static void test_keyfile_forget(void **state)
{
  struct pnut_keyfile_s kf;
  size_t len = two_keys();

  begin(&kf);
  assert_int_equal(pnut_keyfile_set(&kf, "new", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), -EPERM);
  assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
  pnut_keyfile_deinit(&kf);
  assert_int_equal(look(), 2);

  g_file[len - 1] ^= 1;
  spill(g_path, g_file, len);
  assert_int_equal(look(), -EBADMSG);

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -EBADMSG);
  pnut_keyfile_forget(&kf);
  assert_int_equal(slurp(g_path, g_now), len);
  assert_memory_equal(g_now, g_file, len);
  assert_int_equal(pnut_keyfile_set(&kf, "new", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  assert_int_equal(look(), 1);
}

/* What was sealed before is forgotten too: a save after it writes nothing,
 * until the new list is sealed
 */

static void test_keyfile_forget_sealed(void **state)
{
  struct pnut_keyfile_s kf;
  size_t len = two_keys();

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "third", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  pnut_keyfile_forget(&kf);
  assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
  assert_int_equal(slurp(g_path, g_now), len);
  assert_memory_equal(g_now, g_file, len);

  assert_int_equal(pnut_keyfile_set(&kf, "new", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  assert_int_equal(look(), 1);
}

static void test_keyfile_list(void **state)
{
  static const uint8_t none[PNUT_KEY_MAX];
  struct pnut_keyfile_s kf;
  char name[PNUT_KEY_NAME_MAX + 1];

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_set(&kf, "", g_short, 16), -EINVAL);
  memset(name, 'n', sizeof(name));
  name[PNUT_KEY_NAME_MAX] = '\0';
  assert_int_equal(pnut_keyfile_set(&kf, name, g_short, 16), -EINVAL);
  assert_int_equal(pnut_keyfile_set(&kf, "a", g_long, 0), -EINVAL);
  assert_int_equal(pnut_keyfile_set(&kf, "a", g_long, 65), -EINVAL);
  assert_int_equal(kf.count, 0);

  /* The longest name and key, and the shortest */

  name[PNUT_KEY_NAME_MAX - 1] = '\0';
  assert_int_equal(pnut_keyfile_set(&kf, name, g_long, 64), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "b", g_long, 1), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "c", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "d", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "e", g_short, 16), -ENOSPC);
  assert_int_equal(kf.count, MAX);

  /* One changed keeps its place, full or not, and none of the old */

  assert_int_equal(pnut_keyfile_set(&kf, name, g_short, 16), 0);
  assert_int_equal(kf.count, MAX);
  assert_int_equal(kf.keys[0].len, 16);
  assert_memory_equal(kf.keys[0].data, g_short, 16);
  assert_memory_equal(kf.keys[0].data + 16, none, 48);
  assert_int_equal(pnut_keyfile_set(&kf, name, kf.keys[0].data, 8), 0);
  assert_memory_equal(kf.keys[0].data, g_short, 8);
  assert_memory_equal(kf.keys[0].data + 8, none, 56);

  /* One taken off: those after it move up, and it is wiped */

  assert_int_equal(pnut_keyfile_remove(&kf, "x"), -ENOENT);
  assert_int_equal(pnut_keyfile_remove(&kf, "b"), 0);
  assert_int_equal(kf.count, 3);
  assert_null(pnut_keyfile_find(&kf, "b"));
  assert_string_equal(kf.keys[1].name, "c");
  assert_string_equal(kf.keys[2].name, "d");
  assert_memory_equal(kf.keys[3].data, none, 64);
  assert_int_equal(pnut_keyfile_remove(&kf, "d"), 0);
  assert_memory_equal(kf.keys[2].data, none, 64);
  assert_int_equal(kf.count, 2);

  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(kf.count, 2);
  assert_string_equal(kf.keys[0].name, name);
  assert_string_equal(kf.keys[1].name, "c");
  pnut_keyfile_deinit(&kf);

  /* More keys than a list has room for: whether the file is within the
   * room for its bytes or not
   */

  assert_int_equal(pnut_keyfile_init(&kf, g_path, PURPOSE, 1), 0);
  assert_int_equal(pnut_keyfile_secret(&kf, g_secret), 0);
  assert_int_equal(pnut_keyfile_read(&kf), -EFBIG);
  assert_int_equal(kf.count, 0);
  assert_int_equal(pnut_keyfile_seal(&kf), -EPERM);
  pnut_keyfile_deinit(&kf);

  unlink(g_path);
  two_keys();
  assert_int_equal(pnut_keyfile_init(&kf, g_path, PURPOSE, 1), 0);
  assert_int_equal(pnut_keyfile_secret(&kf, g_secret), 0);
  assert_int_equal(pnut_keyfile_read(&kf), -EFBIG);
  pnut_keyfile_deinit(&kf);
  assert_int_equal(look(), 2);
}

/* A list the program wrote in by hand, which runs past nothing and leaves
 * no key in the buffer
 */

static void test_keyfile_spoiled(void **state)
{
  struct pnut_keyfile_s kf;
  struct pnut_key_s *key;
  struct pnut_key_s good;
  int i;

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_set(&kf, "front door", g_long, 64), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "shed", g_short, 16), 0);
  key  = &kf.keys[1];
  good = *key;
  for (i = 0; i < 5; i++)
    {
      switch (i)
        {
          case 0:
            key->len = PNUT_KEY_MAX + 1;
            break;

          case 1:
            key->len = 0;
            break;

          case 2:
            memset(key->name, 'n', sizeof(key->name));
            break;

          case 3:
            key->name[0] = '\0';
            break;

          default:
            kf.max = 1;
            break;
        }

      assert_int_equal(pnut_keyfile_seal(&kf), -EINVAL);
      assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
      assert_false(holds(kf.buf, kf.size, g_long, 8));
      *key   = good;
      kf.max = MAX;
    }

  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  assert_int_equal(look(), 2);
}

static void test_keyfile_given(void **state)
{
  char text[PNUT_KEYFILE_PATH_MAX + 1];
  struct pnut_keyfile_s kf;
  size_t i;

  memset(text, 'p', sizeof(text));
  text[PNUT_KEYFILE_PATH_MAX] = '\0';
  assert_int_equal(pnut_keyfile_init(&kf, text, PURPOSE, 1), -EINVAL);
  assert_int_equal(pnut_keyfile_init(&kf, "", PURPOSE, 1), -EINVAL);
  assert_int_equal(pnut_keyfile_init(&kf, g_path, "", 1), -EINVAL);
  assert_int_equal(pnut_keyfile_init(&kf, g_path, PURPOSE, 0), -EINVAL);
  text[PNUT_KEYFILE_PURPOSE_MAX] = '\0';
  assert_int_equal(pnut_keyfile_init(&kf, g_path, text, 1), -EINVAL);
  pnut_keyfile_deinit(&kf);

  /* The longest purpose there is */

  text[PNUT_KEYFILE_PURPOSE_MAX - 1] = '\0';
  assert_int_equal(pnut_keyfile_init(&kf, g_path, text, 1), 0);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_seal(&kf), -ENOKEY);

  /* What is no secret: too short, too long, not hexadecimal.  None is left
   * from before.
   */

  assert_int_equal(strlen(g_secret), 64);
  assert_int_equal(pnut_keyfile_secret(&kf, g_secret), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_secret(&kf, g_secret + 1), -EINVAL);
  assert_int_equal(pnut_keyfile_seal(&kf), -ENOKEY);
  assert_int_equal(pnut_keyfile_secret(&kf, g_secret + 2), -EINVAL);
  snprintf(text, sizeof(text), "%s0", g_secret);
  assert_int_equal(pnut_keyfile_secret(&kf, text), -EINVAL);
  for (i = 0; i < 64; i += 9)
    {
      snprintf(text, sizeof(text), "%s", g_secret);
      text[i] = 'g';
      assert_int_equal(pnut_keyfile_secret(&kf, text), -EINVAL);
    }

  assert_int_equal(pnut_keyfile_secret(&kf, g_secret), 0);
  assert_int_equal(pnut_keyfile_secret(&kf, ""), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), -ENOKEY);
  memset(text, 0, sizeof(text));
  assert_memory_equal(kf.secret, text, sizeof(kf.secret));
  assert_int_equal(pnut_keyfile_secret(&kf, g_secret), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
}

/* The device stopped while a save was under way: what lies beside the
 * file, and what is read then
 */

static void test_keyfile_stopped(void **state)
{
  struct pnut_keyfile_s kf;
  size_t len = two_keys();
  size_t i;

  /* The new one cut short, the old one there: the old one's */

  for (i = 0; i < len; i += 7)
    {
      spill(g_temp, g_file, i);
      assert_int_equal(look(), 2);
    }

  /* And it is in no save's way */

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
  assert_false(there(g_temp));
  assert_int_equal(look(), 2);

  /* The same, and there was none: there is none yet, and what was left of
   * the first save is gone
   */

  unlink(g_path);
  for (i = 0; i < len; i++)
    {
      spill(g_temp, g_file, i);
      assert_int_equal(look(), -ENOENT);
      assert_false(there(g_temp));
      assert_false(there(g_path));
    }

  /* Whole, and the old one removed already, as NuttX's rename() does: it
   * is put in its place
   */

  spill(g_temp, g_file, len);
  assert_int_equal(look(), 2);
  assert_false(there(g_temp));
  assert_true(there(g_path));

  /* Whole, but for one byte: told, and kept */

  unlink(g_path);
  g_file[60] ^= 1;
  spill(g_temp, g_file, len);
  assert_int_equal(look(), -EBADMSG);
  assert_int_equal(slurp(g_path, g_now), len);
  assert_memory_equal(g_now, g_file, len);
}

#ifndef __NuttX__

/* A save fails at each of its steps.  The old keys stay, nothing is left
 * beside them, and the same save goes through once it can.
 */

static void test_keyfile_save_fails(void **state)
{
  struct pnut_keyfile_s kf;
  size_t len;
  int first;
  int step;

  for (first = 0; first < 2; first++)
    {
      unlink(g_path);
      len = first ? 0 : two_keys();
      for (step = 0; step < 5; step++)
        {
          begin(&kf);
          assert_int_equal(pnut_keyfile_read(&kf), first ? -ENOENT : 0);
          assert_int_equal(pnut_keyfile_set(&kf, "garage", g_short, 16), 0);
          assert_int_equal(pnut_keyfile_seal(&kf), 0);

          /* The first write; after a half; after three quarters */

          g_fail_write  = step < 3 ? step + 1 : 0;
          g_fail_fsync  = step == 3;
          g_fail_rename = step == 4;
          assert_int_equal(pnut_keyfile_save(&kf),
                           step < 3 ? -ENOSPC : -EIO);
          g_fail_write  = 0;
          g_fail_fsync  = false;
          g_fail_rename = false;

          if (first && step == 4)
            {
              /* No old file, and the new one whole beside: it is there for
               * the next start
               */

              assert_true(there(g_temp));
              assert_int_equal(look(), 1);
              unlink(g_path);
            }
          else if (first)
            {
              assert_int_equal(look(), -ENOENT);
            }
          else
            {
              assert_int_equal(slurp(g_path, g_now), len);
              assert_memory_equal(g_now, g_file, len);
              assert_int_equal(look(), 2);
            }

          assert_false(there(g_temp));

          if (step < 4)
            {
              assert_int_equal(pnut_keyfile_save(&kf), 0);
              assert_int_equal(look(), first ? 1 : 3);
              unlink(g_path);
              if (!first)
                {
                  spill(g_path, g_file, len);
                }
            }

          pnut_keyfile_deinit(&kf);
        }
    }
}

/* The same on NuttX, whose rename() removes the old file and may then fail:
 * the new one is the only copy, and stays, at the next start and at the
 * next save, even one that fails too
 */

static void test_keyfile_rename_removes(void **state)
{
  struct pnut_keyfile_s kf;

  two_keys();
  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "garage", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  g_fail_rename    = true;
  g_rename_removes = true;
  assert_int_equal(pnut_keyfile_save(&kf), -EIO);
  assert_false(there(g_path));
  assert_true(there(g_temp));

  /* Still so */

  assert_int_equal(pnut_keyfile_save(&kf), -EIO);
  assert_true(there(g_temp));
  g_fail_rename    = false;
  g_rename_removes = false;

  /* The next save fails as it writes: those of the last one are kept */

  assert_int_equal(pnut_keyfile_set(&kf, "attic", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  g_fail_write = 2;
  assert_int_equal(pnut_keyfile_save(&kf), -ENOSPC);
  g_fail_write = 0;
  assert_false(there(g_temp));
  assert_int_equal(look(), 3);

  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_int_equal(look(), 4);
  pnut_keyfile_deinit(&kf);

  /* At a start that cannot put it in place either: read all the same, and
   * kept through a save that fails
   */

  assert_int_equal(__real_rename(g_path, g_temp), 0);
  g_fail_rename = true;
  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(kf.count, 4);
  assert_int_equal(pnut_keyfile_remove(&kf, "attic"), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), -EIO);
  assert_true(there(g_temp));
  g_fail_rename = false;
  g_fail_write  = 1;
  assert_int_equal(pnut_keyfile_save(&kf), -ENOSPC);
  g_fail_write  = 0;
  assert_int_equal(look(), 4);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_int_equal(look(), 3);
  pnut_keyfile_deinit(&kf);
}

/* The loop changes a key while a worker saves the file, or reads it: what
 * is being written stays what was sealed, and the change is sealed after
 */

static void seal_inside(void)
{
  pnut_keyfile_set(g_kf, "garage", g_short, 16);
  g_ret = pnut_keyfile_seal(g_kf);
}

static void *save_thread(void *arg)
{
  g_ret = pnut_keyfile_save(g_kf);
  atomic_store(&g_ended, true);
  return NULL;
}

static void save_inside(void)
{
  assert_int_equal(pthread_create(&g_thread, NULL, save_thread, NULL), 0);
  usleep(50000);
  g_early = atomic_load(&g_ended);
}

static void test_keyfile_together(void **state)
{
  struct pnut_keyfile_s kf;

  g_kf = &kf;
  two_keys();
  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);

  g_at     = "";
  g_ret    = 1;
  g_inside = seal_inside;
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_null(g_inside);
  assert_int_equal(g_ret, -EBUSY);
  assert_int_equal(kf.count, 3);
  assert_int_equal(look(), 2);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_int_equal(look(), 3);

  /* Sealed twice before the worker came to it: the last is saved, and a
   * second save writes the same
   */

  assert_int_equal(pnut_keyfile_remove(&kf, "garage"), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_remove(&kf, "shed"), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_int_equal(look(), 1);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  assert_int_equal(look(), 1);

  /* A save that comes while the loop seals waits for it */

  assert_int_equal(pnut_keyfile_set(&kf, "attic", g_short, 16), 0);
  g_at     = "/dev/urandom";
  g_inside = save_inside;
  g_early  = true;
  g_ret    = 1;
  atomic_store(&g_ended, false);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_null(g_inside);
  assert_int_equal(pthread_join(g_thread, NULL), 0);
  assert_false(g_early);
  assert_int_equal(g_ret, 0);
  assert_int_equal(look(), 2);

  /* While it is read */

  g_at     = g_path;
  g_ret    = 1;
  g_inside = seal_inside;
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_null(g_inside);
  assert_int_equal(g_ret, -EBUSY);
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  pnut_keyfile_deinit(&kf);
}

/* No random bytes: no secret, and no file, rather than a weak one */

static void test_keyfile_no_random(void **state)
{
  char text[PNUT_KEYFILE_SECRET_TEXT] = "left from before";
  struct pnut_keyfile_s kf;

  g_no_random = true;
  assert_int_equal(pnut_random(g_now, 4), -ENOENT);
  assert_int_equal(pnut_keyfile_newsecret(text), -ENOENT);
  assert_string_equal(text, "");

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_set(&kf, "a", g_short, 16), 0);
  assert_int_equal(pnut_keyfile_seal(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_save(&kf), -EINVAL);
  g_no_random = false;
  assert_int_equal(pnut_keyfile_seal(&kf), 0);
  assert_int_equal(pnut_keyfile_save(&kf), 0);
  pnut_keyfile_deinit(&kf);
}

/* No memory given back holds a key, and neither does the struct */

static void test_keyfile_wiped(void **state)
{
  struct pnut_keyfile_s kf;
  uint8_t secret[PNUT_KEYFILE_SECRET];

  two_keys();
  begin(&kf);
  memcpy(secret, kf.secret, sizeof(secret));
  assert_int_equal(pnut_keyfile_read(&kf), 0);

  g_leaks     = 0;
  g_watch     = g_long;
  g_watch_len = 8;

  /* The watch sees one */

  assert_non_null(memmem(kf.keys, malloc_usable_size(kf.keys), g_long, 8));
  pnut_keyfile_deinit(&kf);
  g_watch = NULL;
  assert_int_equal(g_leaks, 0);
  assert_false(holds((const uint8_t *)&kf, sizeof(kf), secret, 8));

  /* A list forgotten, and one that a file which does not open replaced */

  begin(&kf);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  pnut_keyfile_forget(&kf);
  assert_false(holds((const uint8_t *)kf.keys, MAX * sizeof(kf.keys[0]),
                     g_long, 8));
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  g_file[70] ^= 1;
  spill(g_path, g_file, slurp(g_path, g_now));
  assert_int_equal(pnut_keyfile_read(&kf), -EBADMSG);
  assert_false(holds((const uint8_t *)kf.keys, MAX * sizeof(kf.keys[0]),
                     g_long, 8));
  pnut_keyfile_deinit(&kf);
}

#endif /* !__NuttX__ */

/* A program and its secret in Settings, as keyfile.h has it */

static int program_who(void *arg, pid_t pid, const char **programp)
{
  *programp = "locks";
  return 0;
}

static bool program_runs(void *arg, const char *program, const char *service)
{
  return strcmp(program, "locks") == 0 &&
         strcmp(service, PNUT_TEST_PREFS_OWNER) == 0;
}

static void program_stop(struct pnut_loop_s *loop, struct pnut_timer_s *t,
                         void *arg)
{
  pnut_loop_stop(loop, 0);
}

static void program_save_run(void *arg)
{
  struct program_s *p = arg;

  p->ret = pnut_keyfile_save(&p->keys);
}

static void program_saved(struct pnut_loop_s *loop, void *arg);

/* One save at a time: a change that comes during one is saved after it */

static void program_keep(struct program_s *p)
{
  if (p->saving)
    {
      p->again = true;
      return;
    }

  assert_int_equal(pnut_keyfile_seal(&p->keys), 0);
  assert_true(pnut_job_submit(p->loop, program_save_run, program_saved,
                              p) >= 0);
  p->saving = true;
}

static void program_saved(struct pnut_loop_s *loop, void *arg)
{
  struct program_s *p = arg;

  p->saving = false;
  p->saved  = p->ret == 0;
  if (p->again)
    {
      p->again = false;
      program_keep(p);
      return;
    }

  pnut_loop_stop(p->loop, 0);
}

static void program_fill(struct pnut_loop_s *loop, struct pnut_timer_s *t,
                         void *arg)
{
  struct program_s *p = arg;

  /* The second comes while the first is saved */

  assert_int_equal(pnut_keyfile_set(&p->keys, "front door", g_long, 64), 0);
  program_keep(p);
  assert_int_equal(pnut_keyfile_set(&p->keys, "shed", g_short, 16), 0);
  program_keep(p);
}

static void program_kept(struct pnut_settings_cache_s *cache, int status,
                         uint32_t code, void *arg)
{
  struct program_s *p = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  assert_int_equal(pnut_keyfile_secret(&p->keys, p->fresh), 0);
  pnut_wipe(p->fresh, sizeof(p->fresh));

  /* The first save waits until the secret is on the flash: a few seconds
   * on the phone, where Settings writes it after one; here after 20 ms
   */

  assert_int_equal(pnut_timer_start(p->loop, 200, 0, program_fill, p, NULL),
                   0);
}

static void program_read_run(void *arg)
{
  struct program_s *p = arg;

  p->ret = pnut_keyfile_read(&p->keys);
}

/* What was asked for is done: Settings writes it to the file, a while
 * after its answer
 */

static void program_done(struct pnut_settings_cache_s *cache, int status,
                         uint32_t code, void *arg)
{
  struct program_s *p = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  assert_int_equal(pnut_timer_start(p->loop, 200, 0, program_stop, NULL,
                                    NULL), 0);
}

static void program_was_reset(struct pnut_settings_client_s *client,
                              int status, const pnut_settings_reply_t *out,
                              const pnut_error_t *err, void *arg)
{
  program_done(NULL, status, 0, arg);
}

static void program_phrase(struct pnut_settings_cache_s *cache, int status,
                           uint32_t code, const char *value, void *arg)
{
  struct program_s *p = arg;
  pnut_settings_reset_request_t req;

  assert_int_equal(status, PNUT_STATUS_OK);
  strlcpy(p->phrase, value, sizeof(p->phrase));
  p->level = p->prefs.values.level;

  switch (p->then)
    {
      case PROGRAM_CHANGE:
        assert_int_equal(pnut_test_prefs_set_level(&p->prefs, 3, NULL, NULL),
                         0);
        assert_int_equal(pnut_test_prefs_set_phrase(&p->prefs, "under the "
                                                    "pot", program_done, p),
                         0);
        break;

      case PROGRAM_RESET:
        memset(&req, 0, sizeof(req));
        strcpy(req.owner, PNUT_TEST_PREFS_OWNER);
        assert_int_equal(pnut_settings_reset(&p->client, &req, 0,
                                             program_was_reset, p), 0);
        break;

      default:
        pnut_loop_stop(p->loop, 0);
        break;
    }
}

static void program_read(struct pnut_loop_s *loop, void *arg)
{
  struct program_s *p = arg;

  p->read = p->ret;
  if (p->read == -ENOENT && !p->keys.keyed)
    {
      p->made = true;
      assert_int_equal(pnut_keyfile_newsecret(p->fresh), 0);
      assert_int_equal(pnut_test_prefs_set_token(&p->prefs, p->fresh,
                                                 program_kept, p), 0);
      return;
    }

  assert_int_equal(pnut_test_prefs_get_phrase(&p->prefs, program_phrase, p),
                   0);
}

static void program_secret(struct pnut_settings_cache_s *cache, int status,
                           uint32_t code, const char *value, void *arg)
{
  struct program_s *p = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  assert_int_equal(pnut_keyfile_secret(&p->keys, value), 0);
  assert_true(pnut_job_submit(p->loop, program_read_run, program_read,
                              p) >= 0);
}

static void program_changed(struct pnut_settings_cache_s *cache, int index,
                            void *arg)
{
  struct program_s *p = arg;

  if (index == PNUT_SETTINGS_CACHE_ALL)
    {
      assert_int_equal(pnut_test_prefs_get_token(&p->prefs, program_secret,
                                                 p), 0);
    }
}

static int program_start(struct pnut_module_s *module,
                         struct pnut_loop_s *loop)
{
  struct program_s *p = (struct program_s *)
    ((uint8_t *)module - offsetof(struct program_s, module));

  assert_int_equal(pnut_settings_connect(loop, "settings", NULL, NULL,
                                         &p->client), 0);
  pnut_module_ready(module);
  return pnut_test_prefs_open(module, program_changed, p, &p->prefs);
}

static void program_end(struct pnut_module_s *module,
                        struct pnut_loop_s *loop)
{
  struct program_s *p = (struct program_s *)
    ((uint8_t *)module - offsetof(struct program_s, module));

  pnut_test_prefs_close(&p->prefs);
  pnut_settings_disconnect(&p->client);
}

static void program_run(struct program_s *p, enum program_then_e then)
{
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;

  memset(p, 0, sizeof(*p));
  p->read = 1;
  p->then = then;
  assert_int_equal(pnut_keyfile_init(&p->keys, g_path, PURPOSE, MAX), 0);

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  assert_int_equal(pnut_loop_create(&config, &p->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir              = g_dir;
  sconfig.limits.owners    = 2;
  sconfig.limits.per_owner = 16;
  sconfig.limits.secrets   = 2;
  sconfig.delay            = 20;
  sconfig.who              = program_who;
  sconfig.runs             = program_runs;
  settings_init(&p->settings, &sconfig);
  assert_int_equal(pnut_module_add(p->loop, &p->settings.module), 0);

  p->module.name  = "locks";
  p->module.start = program_start;
  p->module.stop  = program_end;
  assert_int_equal(pnut_module_add(p->loop, &p->module), 0);

  pnut_timer_start(p->loop, 3000, 0, program_stop, NULL, NULL);
  assert_int_equal(pnut_loop_run(p->loop), 0);
  pnut_loop_destroy(p->loop);
  settings_deinit(&p->settings);
}

/* Started again, the program has the keys it made at its first start */

static void program_again(struct program_s *p, enum program_then_e then)
{
  program_run(p, then);
  assert_int_equal(p->read, 0);
  assert_false(p->made);
  assert_int_equal(p->keys.count, 2);
  assert_string_equal(p->keys.keys[0].name, "front door");
  assert_memory_equal(p->keys.keys[0].data, g_long, 64);
  assert_string_equal(p->keys.keys[1].name, "shed");
  assert_memory_equal(p->keys.keys[1].data, g_short, 16);
  pnut_keyfile_deinit(&p->keys);
}

static void test_keyfile_program(void **state)
{
  static struct program_s p;

  /* Its first start: no file, no secret; it makes both */

  program_run(&p, PROGRAM_NOTHING);
  assert_int_equal(p.read, -ENOENT);
  assert_true(p.made);
  assert_true(p.saved);
  pnut_keyfile_deinit(&p.keys);

  /* The next: the secret comes back from Settings, and opens the file */

  program_again(&p, PROGRAM_NOTHING);
}

/* Its settings reset to their defaults: after a restart the file opens as
 * before, its secret still in Settings, where the program's other secret
 * is gone and its other settings are the defaults
 */

static void test_keyfile_reset(void **state)
{
  static struct program_s p;

  program_run(&p, PROGRAM_NOTHING);
  assert_true(p.saved);
  pnut_keyfile_deinit(&p.keys);

  program_again(&p, PROGRAM_CHANGE);
  assert_string_equal(p.phrase, "");
  assert_int_equal(p.level, 10);

  program_again(&p, PROGRAM_RESET);
  assert_string_equal(p.phrase, "under the pot");
  assert_int_equal(p.level, 3);

  program_again(&p, PROGRAM_NOTHING);
  assert_string_equal(p.phrase, "");
  assert_int_equal(p.level, 10);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_keyfile_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_changed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_cut, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_foreign, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_forget, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_forget_sealed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_list, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_spoiled, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_given, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_stopped, setup, teardown),
#ifndef __NuttX__
    cmocka_unit_test_setup_teardown(test_keyfile_save_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_rename_removes, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_together, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_no_random, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_wiped, setup, teardown),
#endif
    cmocka_unit_test_setup_teardown(test_keyfile_program, setup, teardown),
    cmocka_unit_test_setup_teardown(test_keyfile_reset, setup, teardown),
  };

  return cmocka_run_group_tests_name("keyfile", tests, NULL, NULL);
}
