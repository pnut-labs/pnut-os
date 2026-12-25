/****************************************************************************
 * pnut-os/src/lib/keyfile.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Sealed key files (pnut/keyfile.h).  A file is, its numbers
 * little-endian:
 *
 *    0   4  "PNKF"
 *    4   1  the version, 1
 *    5   3  zero
 *    8   4  the file's length
 *   12  24  the nonce, fresh for each write
 *   36      the keys, encrypted: each a name's length (1), the name, a
 *           key's length (1), the key
 *   end 16  XChaCha20-Poly1305's tag, of these, the first 12 bytes and the
 *           file's purpose
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sodium.h>

#include <pnut/crypto.h>
#include <pnut/keyfile.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define KEYFILE_VERSION   1

#define KEYFILE_AT_VER    4
#define KEYFILE_AT_LEN    8
#define KEYFILE_AT_NONCE  12
#define KEYFILE_NONCE     crypto_aead_xchacha20poly1305_ietf_NPUBBYTES
#define KEYFILE_AT_KEYS   (KEYFILE_AT_NONCE + KEYFILE_NONCE)
#define KEYFILE_TAG       crypto_aead_xchacha20poly1305_ietf_ABYTES

/* The smallest file, of no keys, and a key's room in one at most: a length
 * and a name without its NUL, a length and the key
 */

#define KEYFILE_MIN       (KEYFILE_AT_KEYS + KEYFILE_TAG)
#define KEYFILE_KEY_ROOM  (PNUT_KEY_NAME_MAX + 1 + PNUT_KEY_MAX)

/* The associated data: the bytes before the nonce, then the purpose */

#define KEYFILE_AD_MAX    (KEYFILE_AT_NONCE + PNUT_KEYFILE_PURPOSE_MAX)

/* <path>.new */

#define KEYFILE_TEMP      ".new"
#define KEYFILE_TEMP_MAX  (PNUT_KEYFILE_PATH_MAX + sizeof(KEYFILE_TEMP))

#if PNUT_KEYFILE_SECRET != crypto_aead_xchacha20poly1305_ietf_KEYBYTES
#  error "PNUT_KEYFILE_SECRET is not the cipher's key"
#endif

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const uint8_t g_keyfile_magic[KEYFILE_AT_VER] =
{
  'P', 'N', 'K', 'F'
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: keyfile_key_ok
 *
 * Description:
 *   Whether a key's name and length are ones a file has room for.
 *
 ****************************************************************************/

static bool keyfile_key_ok(FAR const char *name, size_t len)
{
  size_t namelen = strnlen(name, PNUT_KEY_NAME_MAX);

  return namelen > 0 && namelen < PNUT_KEY_NAME_MAX &&
         len > 0 && len <= PNUT_KEY_MAX;
}

/****************************************************************************
 * Name: keyfile_length
 *
 * Description:
 *   The length a file's first bytes give; 0 when they are not a key
 *   file's, or there are too few.
 *
 ****************************************************************************/

static uint32_t keyfile_length(FAR const uint8_t *buf, size_t got)
{
  if (got < KEYFILE_AT_NONCE ||
      memcmp(buf, g_keyfile_magic, sizeof(g_keyfile_magic)) != 0)
    {
      return 0;
    }

  return (uint32_t)buf[KEYFILE_AT_LEN] |
         (uint32_t)buf[KEYFILE_AT_LEN + 1] << 8 |
         (uint32_t)buf[KEYFILE_AT_LEN + 2] << 16 |
         (uint32_t)buf[KEYFILE_AT_LEN + 3] << 24;
}

/****************************************************************************
 * Name: keyfile_ad
 *
 * Description:
 *   The associated data: a file sealed for one purpose does not open for
 *   another.
 *
 ****************************************************************************/

static size_t keyfile_ad(FAR const struct pnut_keyfile_s *kf,
                         FAR uint8_t *ad)
{
  size_t len = strlen(kf->purpose);

  memcpy(ad, kf->buf, KEYFILE_AT_NONCE);
  memcpy(ad + KEYFILE_AT_NONCE, kf->purpose, len);
  return KEYFILE_AT_NONCE + len;
}

/****************************************************************************
 * Name: keyfile_temp
 ****************************************************************************/

static void keyfile_temp(FAR const struct pnut_keyfile_s *kf,
                         FAR char *temp)
{
  snprintf(temp, KEYFILE_TEMP_MAX, "%s%s", kf->path, KEYFILE_TEMP);
}

/****************************************************************************
 * Name: keyfile_load
 *
 * Description:
 *   A file's bytes into the buffer, as many as it has room for.
 *
 * Returned Value:
 *   How many were read, and the file's own size in *sizep; a negated errno
 *   value.
 *
 ****************************************************************************/

static ssize_t keyfile_load(FAR struct pnut_keyfile_s *kf,
                            FAR const char *path, FAR off_t *sizep)
{
  struct stat st;
  size_t got = 0;
  ssize_t n = 1;
  int ret = OK;
  int fd;

  fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  /* NuttX opens a folder too */

  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode))
    {
      ret = -EISDIR;
    }

  while (ret == OK && n > 0 && got < kf->size)
    {
      n = read(fd, kf->buf + got, kf->size - got);
      if (n > 0)
        {
          got += n;
        }
      else if (n < 0 && errno == EINTR)
        {
          n = 1;
        }
      else if (n < 0)
        {
          ret = -errno;
        }
    }

  close(fd);
  if (ret < 0)
    {
      return ret;
    }

  *sizep = st.st_size;
  return (ssize_t)got;
}

/****************************************************************************
 * Name: keyfile_find_file
 *
 * Description:
 *   The file's bytes into the buffer.  NuttX's rename() removes the old
 *   file before it puts the new one in its place: when the device stopped
 *   between the two, the new one is still beside it, whole, and is put in
 *   place here, or by the next save.  One cut short there is a first save
 *   that never ended: there is no file.
 *
 ****************************************************************************/

static ssize_t keyfile_find_file(FAR struct pnut_keyfile_s *kf,
                                 FAR off_t *sizep)
{
  char temp[KEYFILE_TEMP_MAX];
  uint32_t length;
  ssize_t got;

  got = keyfile_load(kf, kf->path, sizep);
  if (got != -ENOENT)
    {
      return got;
    }

  keyfile_temp(kf, temp);
  got = keyfile_load(kf, temp, sizep);
  if (got < 0)
    {
      return got;
    }

  length = keyfile_length(kf->buf, got);
  if (got < KEYFILE_MIN || length > (uint64_t)*sizep)
    {
      unlink(temp);
      return -ENOENT;
    }

  kf->beside = rename(temp, kf->path) < 0;
  return got;
}

/****************************************************************************
 * Name: keyfile_parse
 *
 * Description:
 *   The keys, decrypted, made the list.
 *
 ****************************************************************************/

static int keyfile_parse(FAR struct pnut_keyfile_s *kf,
                         FAR const uint8_t *p, size_t len)
{
  FAR const char *name;
  FAR struct pnut_key_s *key;
  size_t namelen;
  size_t keylen;

  while (len > 0)
    {
      namelen = p[0];
      if (namelen == 0 || namelen >= PNUT_KEY_NAME_MAX || len < namelen + 2)
        {
          return -EBADMSG;
        }

      name   = (FAR const char *)p + 1;
      keylen = p[namelen + 1];
      if (keylen == 0 || keylen > PNUT_KEY_MAX ||
          len < namelen + 2 + keylen || strnlen(name, namelen) != namelen)
        {
          return -EBADMSG;
        }

      if (kf->count == kf->max)
        {
          return -EFBIG;
        }

      key = &kf->keys[kf->count++];
      memset(key, 0, sizeof(*key));
      memcpy(key->name, name, namelen);
      memcpy(key->data, p + namelen + 2, keylen);
      key->len = (uint8_t)keylen;

      p   += namelen + 2 + keylen;
      len -= namelen + 2 + keylen;
    }

  return OK;
}

/****************************************************************************
 * Name: keyfile_open
 *
 * Description:
 *   Open the file in the buffer: got bytes of it, of size on the flash.
 *
 ****************************************************************************/

static int keyfile_open(FAR struct pnut_keyfile_s *kf, size_t got,
                        off_t size)
{
  uint8_t ad[KEYFILE_AD_MAX];
  FAR uint8_t *keys = kf->buf + KEYFILE_AT_KEYS;
  unsigned long long len;
  size_t adlen;

  if (keyfile_length(kf->buf, got) == 0)
    {
      return -EBADMSG;
    }

  if (kf->buf[KEYFILE_AT_VER] > KEYFILE_VERSION)
    {
      return -ENOTSUP;
    }

  if (kf->buf[KEYFILE_AT_VER] != KEYFILE_VERSION || size < KEYFILE_MIN ||
      keyfile_length(kf->buf, got) != (uint64_t)size)
    {
      return -EBADMSG;
    }

  if ((uint64_t)size > kf->size)
    {
      return -EFBIG;
    }

  if (got != (size_t)size)
    {
      return -EIO;
    }

  if (!kf->keyed)
    {
      return -ENOKEY;
    }

  adlen = keyfile_ad(kf, ad);
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
        keys, &len, NULL, keys, got - KEYFILE_AT_KEYS, ad, adlen,
        kf->buf + KEYFILE_AT_NONCE, kf->secret) != 0)
    {
      return -EBADMSG;
    }

  return keyfile_parse(kf, keys, len);
}

/****************************************************************************
 * Name: keyfile_wipe_list
 ****************************************************************************/

static void keyfile_wipe_list(FAR struct pnut_keyfile_s *kf)
{
  sodium_memzero(kf->keys, kf->max * sizeof(kf->keys[0]));
  kf->count = 0;
}

/****************************************************************************
 * Name: keyfile_write
 *
 * Description:
 *   What was sealed into a file of its own, made afresh, and to the flash.
 *
 ****************************************************************************/

static int keyfile_write(FAR const struct pnut_keyfile_s *kf,
                         FAR const char *temp)
{
  size_t done = 0;
  ssize_t n;
  int ret = OK;
  int fd;

  /* Never through a link left at its name */

  unlink(temp);
  fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
            0600);
  if (fd < 0)
    {
      return -errno;
    }

  while (ret == OK && done < kf->len)
    {
      n = write(fd, kf->buf + done, kf->len - done);
      if (n > 0)
        {
          done += n;
        }
      else if (n == 0 || errno != EINTR)
        {
          ret = n == 0 ? -EIO : -errno;
        }
    }

  /* A file system without sync has nothing to flush */

  if (ret == OK && fsync(fd) < 0 && errno != EINVAL && errno != ENOSYS)
    {
      ret = -errno;
    }

  if (close(fd) < 0 && ret == OK)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

/****************************************************************************
 * Name: keyfile_seal
 ****************************************************************************/

static int keyfile_seal(FAR struct pnut_keyfile_s *kf)
{
  uint8_t ad[KEYFILE_AD_MAX];
  FAR const struct pnut_key_s *key;
  FAR uint8_t *keys = kf->buf + KEYFILE_AT_KEYS;
  FAR uint8_t *p = keys;
  unsigned long long len;
  size_t adlen;
  uint8_t namelen;
  uint16_t i;
  int ret;

  kf->len = 0;
  if (!kf->ready)
    {
      return -EPERM;
    }

  if (!kf->keyed)
    {
      return -ENOKEY;
    }

  /* The program can write to the list, past these calls: nothing in it may
   * run past the buffer, nor half of it stay there
   */

  if (kf->count > kf->max)
    {
      return -EINVAL;
    }

  for (i = 0; i < kf->count; i++)
    {
      if (!keyfile_key_ok(kf->keys[i].name, kf->keys[i].len))
        {
          return -EINVAL;
        }
    }

  ret = pnut_random(kf->buf + KEYFILE_AT_NONCE, KEYFILE_NONCE);
  if (ret < 0)
    {
      return ret;
    }

  for (i = 0; i < kf->count; i++)
    {
      key     = &kf->keys[i];
      namelen = (uint8_t)strlen(key->name);
      *p++    = namelen;
      memcpy(p, key->name, namelen);
      p      += namelen;
      *p++    = key->len;
      memcpy(p, key->data, key->len);
      p      += key->len;
    }

  len = KEYFILE_MIN + (p - keys);
  memset(kf->buf, 0, KEYFILE_AT_NONCE);
  memcpy(kf->buf, g_keyfile_magic, sizeof(g_keyfile_magic));
  kf->buf[KEYFILE_AT_VER]     = KEYFILE_VERSION;
  kf->buf[KEYFILE_AT_LEN]     = (uint8_t)len;
  kf->buf[KEYFILE_AT_LEN + 1] = (uint8_t)(len >> 8);
  kf->buf[KEYFILE_AT_LEN + 2] = (uint8_t)(len >> 16);
  kf->buf[KEYFILE_AT_LEN + 3] = (uint8_t)(len >> 24);

  /* Encrypted where it lies: no plaintext stays in the buffer */

  adlen = keyfile_ad(kf, ad);
  crypto_aead_xchacha20poly1305_ietf_encrypt(keys, &len, keys, p - keys,
                                             ad, adlen, NULL,
                                             kf->buf + KEYFILE_AT_NONCE,
                                             kf->secret);
  kf->len = KEYFILE_AT_KEYS + len;
  atomic_store(&kf->stale, false);
  return OK;
}

/****************************************************************************
 * Name: keyfile_save
 ****************************************************************************/

static int keyfile_save(FAR struct pnut_keyfile_s *kf)
{
  char temp[KEYFILE_TEMP_MAX];
  struct stat st;
  int ret;

  if (kf->len == 0 || atomic_load(&kf->stale))
    {
      return -EINVAL;
    }

  keyfile_temp(kf, temp);

  /* A rename() that failed after it removed the old file, as NuttX's does,
   * left the new one beside its place, the only copy: it goes there before
   * it is written over
   */

  if (kf->beside)
    {
      if (rename(temp, kf->path) < 0)
        {
          return -errno;
        }

      kf->beside = false;
    }

  ret = keyfile_write(kf, temp);
  if (ret < 0)
    {
      return ret;
    }

  /* A rename onto a folder would put the file inside it, on NuttX */

  if (lstat(kf->path, &st) == 0 && !S_ISREG(st.st_mode))
    {
      ret = -EISDIR;
    }
  else if (rename(temp, kf->path) < 0)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      kf->beside = lstat(kf->path, &st) < 0 && errno == ENOENT;
      if (!kf->beside)
        {
          unlink(temp);
        }
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_keyfile_init(FAR struct pnut_keyfile_s *kf, FAR const char *path,
                      FAR const char *purpose, uint16_t max)
{
  size_t pathlen = strnlen(path, PNUT_KEYFILE_PATH_MAX);
  size_t purposelen = strnlen(purpose, PNUT_KEYFILE_PURPOSE_MAX);

  memset(kf, 0, sizeof(*kf));
  if (pathlen == 0 || pathlen == PNUT_KEYFILE_PATH_MAX ||
      purposelen == 0 || purposelen == PNUT_KEYFILE_PURPOSE_MAX || max == 0)
    {
      return -EINVAL;
    }

  kf->path    = path;
  kf->purpose = purpose;
  kf->max     = max;
  kf->size    = KEYFILE_MIN + (size_t)max * KEYFILE_KEY_ROOM;
  kf->keys    = calloc(max, sizeof(kf->keys[0]));
  kf->buf     = malloc(kf->size);
  if (kf->keys == NULL || kf->buf == NULL)
    {
      free(kf->keys);
      free(kf->buf);
      memset(kf, 0, sizeof(*kf));
      return -ENOMEM;
    }

  pthread_mutex_init(&kf->lock, NULL);
  return OK;
}

void pnut_keyfile_deinit(FAR struct pnut_keyfile_s *kf)
{
  if (kf->keys != NULL)
    {
      keyfile_wipe_list(kf);
      sodium_memzero(kf->buf, kf->size);
      pthread_mutex_destroy(&kf->lock);
    }

  free(kf->keys);
  free(kf->buf);
  sodium_memzero(kf, sizeof(*kf));
}

int pnut_keyfile_newsecret(FAR char *text)
{
  uint8_t secret[PNUT_KEYFILE_SECRET];
  int ret;

  text[0] = '\0';
  ret = pnut_random(secret, sizeof(secret));
  if (ret == OK)
    {
      sodium_bin2hex(text, PNUT_KEYFILE_SECRET_TEXT, secret,
                     sizeof(secret));
    }

  sodium_memzero(secret, sizeof(secret));
  return ret;
}

int pnut_keyfile_secret(FAR struct pnut_keyfile_s *kf, FAR const char *text)
{
  size_t len = strnlen(text, PNUT_KEYFILE_SECRET_TEXT);

  kf->keyed = len == PNUT_KEYFILE_SECRET_TEXT - 1 &&
              sodium_hex2bin(kf->secret, sizeof(kf->secret), text, len,
                             NULL, NULL, NULL) == 0;
  if (!kf->keyed)
    {
      sodium_memzero(kf->secret, sizeof(kf->secret));
    }

  return kf->keyed || len == 0 ? OK : -EINVAL;
}

int pnut_keyfile_read(FAR struct pnut_keyfile_s *kf)
{
  ssize_t got;
  off_t size;
  int ret;

  pthread_mutex_lock(&kf->lock);
  keyfile_wipe_list(kf);
  kf->len    = 0;
  kf->beside = false;

  got = keyfile_find_file(kf, &size);
  ret = got < 0 ? (int)got : keyfile_open(kf, got, size);
  kf->ready = ret == OK || ret == -ENOENT;

  /* The keys were decrypted in the buffer, and of a file refused none are
   * kept
   */

  sodium_memzero(kf->buf, kf->size);
  if (ret < 0)
    {
      keyfile_wipe_list(kf);
    }

  pthread_mutex_unlock(&kf->lock);
  return ret;
}

void pnut_keyfile_forget(FAR struct pnut_keyfile_s *kf)
{
  /* What is sealed goes too, but a worker may be writing it, and the loop
   * does not wait for one: only marked
   */

  atomic_store(&kf->stale, true);
  keyfile_wipe_list(kf);
  kf->ready = true;
}

FAR const struct pnut_key_s *
pnut_keyfile_find(FAR const struct pnut_keyfile_s *kf, FAR const char *name)
{
  uint16_t i;

  for (i = 0; i < kf->count; i++)
    {
      if (strcmp(kf->keys[i].name, name) == 0)
        {
          return &kf->keys[i];
        }
    }

  return NULL;
}

int pnut_keyfile_set(FAR struct pnut_keyfile_s *kf, FAR const char *name,
                     FAR const void *data, size_t len)
{
  FAR const struct pnut_key_s *found;
  FAR struct pnut_key_s *key;

  if (!keyfile_key_ok(name, len))
    {
      return -EINVAL;
    }

  found = pnut_keyfile_find(kf, name);
  if (found != NULL)
    {
      key = &kf->keys[found - kf->keys];
    }
  else if (kf->count < kf->max)
    {
      key = &kf->keys[kf->count++];
      memcpy(key->name, name, strlen(name) + 1);
    }
  else
    {
      return -ENOSPC;
    }

  /* data may be this key's own; what a longer one left goes */

  memmove(key->data, data, len);
  sodium_memzero(key->data + len, PNUT_KEY_MAX - len);
  key->len = (uint8_t)len;
  return OK;
}

int pnut_keyfile_remove(FAR struct pnut_keyfile_s *kf, FAR const char *name)
{
  FAR const struct pnut_key_s *found = pnut_keyfile_find(kf, name);
  size_t i;

  if (found == NULL)
    {
      return -ENOENT;
    }

  i = found - kf->keys;
  kf->count--;
  memmove(&kf->keys[i], &kf->keys[i + 1],
          (kf->count - i) * sizeof(kf->keys[0]));
  sodium_memzero(&kf->keys[kf->count], sizeof(kf->keys[0]));
  return OK;
}

int pnut_keyfile_seal(FAR struct pnut_keyfile_s *kf)
{
  int ret;

  /* A worker holds the lock as long as it writes the file: the loop does
   * not wait for it
   */

  if (pthread_mutex_trylock(&kf->lock) != 0)
    {
      return -EBUSY;
    }

  ret = keyfile_seal(kf);
  pthread_mutex_unlock(&kf->lock);
  return ret;
}

int pnut_keyfile_save(FAR struct pnut_keyfile_s *kf)
{
  int ret;

  pthread_mutex_lock(&kf->lock);
  ret = keyfile_save(kf);
  pthread_mutex_unlock(&kf->lock);
  return ret;
}
