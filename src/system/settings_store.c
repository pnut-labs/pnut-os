/****************************************************************************
 * pnut-os/src/system/settings_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/msg.h>

#include <sodium.h>

#include "settings_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A sealed secret: XChaCha20-Poly1305's nonce, then the ciphertext and
 * its tag
 */

#define SETTINGS_NONCE  crypto_aead_xchacha20poly1305_ietf_NPUBBYTES
#define SETTINGS_TAG    crypto_aead_xchacha20poly1305_ietf_ABYTES

#if SETTINGS_NONCE + SETTINGS_TAG != SETTINGS_SEALED_EXTRA
#  error "SETTINGS_SEALED_EXTRA is not the nonce and the tag"
#endif

#if crypto_aead_xchacha20poly1305_ietf_KEYBYTES != SETTINGS_KEY_BYTES
#  error "SETTINGS_KEY_BYTES is not the cipher's key"
#endif

/* The associated data: the owner, a NUL, the key */

#define SETTINGS_AD_MAX  (2 * (SETTINGS_NAME_MAX + 1))

/* A page's settings at most (settings.proto) */

#define SETTINGS_PAGE_MAX \
  (sizeof(((FAR pnut_settings_register_request_t *)0)->settings) / \
   sizeof(pnut_setting_t))

#define SETTINGS_LIST_MAX \
  (sizeof(((FAR pnut_settings_values_t *)0)->entries) / \
   sizeof(pnut_settings_entry_t))

#define SETTINGS_DESCRIBE_MAX \
  (sizeof(((FAR pnut_settings_schema_t *)0)->settings) / \
   sizeof(pnut_setting_t))

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct settings_choice_s
{
  FAR struct settings_choice_s *next;
  char name[sizeof(((FAR pnut_setting_t *)0)->choices[0])];
};

struct settings_text_s
{
  char text[SETTINGS_TEXT_MAX + 1];
};

/* A secret's value as kept, sealed: the nonce, the ciphertext and its
 * tag, len bytes of them
 */

struct settings_sealed_s
{
  uint16_t len;
  uint8_t data[SETTINGS_SEALED_MAX];
};

/* A value, as its entry's type says */

union settings_val_u
{
  bool boolean;
  int64_t integer;
  uint8_t choice;                 /* Its place among the choices */
  FAR struct settings_text_s *text;
  FAR struct settings_sealed_s *sealed;   /* A secret's, or NULL */
};

/* A setting: its schema and its value */

struct settings_entry_s
{
  FAR struct settings_entry_s *next;     /* The owner's next, by key */
  char key[SETTINGS_NAME_MAX + 1];
  char label[sizeof(((FAR pnut_setting_t *)0)->label)];
  char group[sizeof(((FAR pnut_setting_t *)0)->group)];
  char unit[sizeof(((FAR pnut_setting_t *)0)->unit)];
  uint8_t type;                          /* pnut_setting_type_t */
  uint8_t nchoices;
  bool is_public;
  bool keep_on_reset;                    /* A secret's: a reset leaves it */
  bool declared;                         /* In the schema registering */
  uint8_t flash;                         /* A secret's: settings_flash_e */
  uint32_t max_length;
  int64_t min;
  int64_t max;
  FAR struct settings_choice_s *choices;
  union settings_val_u value;
  union settings_val_u def;
};

struct settings_owner_s
{
  char name[SETTINGS_NAME_MAX + 1];      /* Empty: a free place */
  FAR struct settings_entry_s *entries;  /* By key */
  bool registering;                      /* Between its first and last */
  bool loading;                          /* Its file is being read */
  bool loaded;                           /* Its file has been read */
  bool dirty;                            /* Changed since encoded */
  bool held;                             /* Its file is not written */
  uint16_t count;                        /* Its settings */
  uint8_t failures;                      /* Writes failed in a row */
  uint64_t retry;                        /* Not tried before this time */
};

/* What the file decoder needs */

struct settings_decode_s
{
  FAR struct settings_store_s *store;
  FAR struct settings_owner_s *owner;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: settings_name_ok
 *
 * Description:
 *   A key: lowercase letters, digits, dots and underscores.  An owner, a
 *   service's name or an app's id, may have hyphens too; it names a file,
 *   so it never starts with a dot, and its file's name while it is being
 *   written, <owner>.pb.new, fits the file system's names (NAME_MAX).
 *
 ****************************************************************************/

static bool settings_name_ok(FAR const char *name, bool owner)
{
  size_t i;

  if (name[0] == '\0' || name[0] == '.')
    {
      return false;
    }

  for (i = 0; name[i] != '\0'; i++)
    {
      if (i >= SETTINGS_NAME_MAX)
        {
          return false;
        }

      if ((name[i] < 'a' || name[i] > 'z') &&
          (name[i] < '0' || name[i] > '9') &&
          name[i] != '.' && name[i] != '_' &&
          (!owner || name[i] != '-'))
        {
          return false;
        }
    }

  return !owner || i + sizeof(".pb.new") - 1 <= NAME_MAX;
}

/****************************************************************************
 * Name: settings_owner_find
 ****************************************************************************/

static FAR struct settings_owner_s *
settings_owner_find(FAR struct settings_store_s *store, FAR const char *name)
{
  uint8_t i;

  for (i = 0; i < store->nowners; i++)
    {
      if (store->owners[i].name[0] != '\0' &&
          strcmp(store->owners[i].name, name) == 0)
        {
          return &store->owners[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: settings_entry_find
 ****************************************************************************/

static FAR struct settings_entry_s *
settings_entry_find(FAR struct settings_owner_s *owner, FAR const char *key)
{
  FAR struct settings_entry_s *entry = NULL;
  int cmp;

  for (entry = owner->entries; entry != NULL; entry = entry->next)
    {
      cmp = strcmp(entry->key, key);
      if (cmp == 0)
        {
          return entry;
        }

      if (cmp > 0)
        {
          break;
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: settings_entry_insert
 *
 * Description:
 *   Put an entry in its owner's list, in the order of the keys.
 *
 ****************************************************************************/

static void settings_entry_insert(FAR struct settings_owner_s *owner,
                                  FAR struct settings_entry_s *entry)
{
  FAR struct settings_entry_s **link = &owner->entries;

  while (*link != NULL && strcmp((*link)->key, entry->key) < 0)
    {
      link = &(*link)->next;
    }

  entry->next = *link;
  *link       = entry;
}

/****************************************************************************
 * Name: settings_heap_reserve, settings_heap_take, settings_heap_give,
 *       settings_heap_unreserve
 *
 * Description:
 *   Objects from the heap: n reserved first (-ENOMEM if the heap has no
 *   room, those reserved kept until unreserved), then taken zeroed one by
 *   one, and given back to the heap.
 *
 ****************************************************************************/

static int settings_heap_reserve(FAR struct settings_heap_s *heap, int n)
{
  FAR void **obj;
  int i;

  for (i = 0; i < n; i++)
    {
      obj = calloc(1, heap->size);
      if (obj == NULL)
        {
          return -ENOMEM;
        }

      *obj        = heap->spare;
      heap->spare = obj;
    }

  return OK;
}

static FAR void *settings_heap_take(FAR struct settings_heap_s *heap)
{
  FAR void **obj = heap->spare;

  /* Reserved beforehand, always: the callers count what they take */

  heap->spare = *obj;
  memset(obj, 0, heap->size);
  heap->used++;
  return obj;
}

static void settings_heap_give(FAR struct settings_heap_s *heap,
                               FAR void *obj)
{
  if (obj != NULL)
    {
      free(obj);
      heap->used--;
    }
}

static void settings_heap_unreserve(FAR struct settings_heap_s *heap)
{
  FAR void **obj;

  while (heap->spare != NULL)
    {
      obj         = heap->spare;
      heap->spare = *obj;
      free(obj);
    }
}

/****************************************************************************
 * Name: settings_entry_release
 *
 * Description:
 *   Give back to the heap what an entry's type took.
 *
 ****************************************************************************/

static void settings_entry_release(FAR struct settings_store_s *store,
                                   FAR struct settings_entry_s *entry)
{
  FAR struct settings_choice_s *choice;

  if (entry->type == PNUT_SETTING_TYPE_STRING)
    {
      settings_heap_give(&store->texts, entry->value.text);
      settings_heap_give(&store->texts, entry->def.text);
      entry->value.text = NULL;
      entry->def.text   = NULL;
    }

  if (entry->type == PNUT_SETTING_TYPE_SECRET)
    {
      pnut_pool_free(&store->sealed, entry->value.sealed);
      entry->value.sealed = NULL;
    }

  while (entry->choices != NULL)
    {
      choice         = entry->choices;
      entry->choices = choice->next;
      settings_heap_give(&store->choices, choice);
    }

  entry->nchoices = 0;
}

/****************************************************************************
 * Name: settings_choice_find
 *
 * Description:
 *   A name's place among an entry's choices, or -1.
 *
 ****************************************************************************/

static int settings_choice_find(FAR const struct settings_entry_s *entry,
                                FAR const char *name)
{
  FAR const struct settings_choice_s *choice;
  int i = 0;

  for (choice = entry->choices; choice != NULL; choice = choice->next, i++)
    {
      if (strcmp(choice->name, name) == 0)
        {
          return i;
        }
    }

  return -1;
}

/****************************************************************************
 * Name: settings_choice_name
 ****************************************************************************/

static FAR const char *
settings_choice_name(FAR const struct settings_entry_s *entry, int index)
{
  FAR const struct settings_choice_s *choice = entry->choices;

  while (choice != NULL && index-- > 0)
    {
      choice = choice->next;
    }

  return choice != NULL ? choice->name : "";
}

/****************************************************************************
 * Name: settings_value_get
 *
 * Description:
 *   An entry's value, or its default, as it travels.
 *
 ****************************************************************************/

static void settings_value_get(FAR const struct settings_entry_s *entry,
                               FAR const union settings_val_u *val,
                               FAR pnut_setting_value_t *out)
{
  memset(out, 0, sizeof(*out));

  switch (entry->type)
    {
      case PNUT_SETTING_TYPE_BOOLEAN:
        out->which_value   = PNUT_SETTING_VALUE_BOOLEAN_TAG;
        out->value.boolean = val->boolean;
        break;

      case PNUT_SETTING_TYPE_INTEGER:
        out->which_value   = PNUT_SETTING_VALUE_INTEGER_TAG;
        out->value.integer = val->integer;
        break;

      case PNUT_SETTING_TYPE_STRING:
        out->which_value = PNUT_SETTING_VALUE_TEXT_TAG;
        strlcpy(out->value.text, val->text->text, sizeof(out->value.text));
        break;

      case PNUT_SETTING_TYPE_CHOICE:
        out->which_value = PNUT_SETTING_VALUE_TEXT_TAG;
        strlcpy(out->value.text, settings_choice_name(entry, val->choice),
                sizeof(out->value.text));
        break;

      default:
        break;
    }
}

/****************************************************************************
 * Name: settings_value_check
 *
 * Description:
 *   Whether a value fits an entry's schema.
 *
 ****************************************************************************/

static int settings_value_check(FAR const struct settings_entry_s *entry,
                                FAR const pnut_setting_value_t *value,
                                FAR uint32_t *code)
{
  pb_size_t which;

  switch (entry->type)
    {
      case PNUT_SETTING_TYPE_BOOLEAN:
        which = PNUT_SETTING_VALUE_BOOLEAN_TAG;
        break;

      case PNUT_SETTING_TYPE_INTEGER:
        which = PNUT_SETTING_VALUE_INTEGER_TAG;
        break;

      case PNUT_SETTING_TYPE_STRING:
      case PNUT_SETTING_TYPE_CHOICE:
        which = PNUT_SETTING_VALUE_TEXT_TAG;
        break;

      default:
        *code = PNUT_SETTINGS_ERROR_CODE_SECRET;
        return PNUT_STATUS_UNAVAILABLE;
    }

  if (value->which_value != which)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE;
      return PNUT_STATUS_INVALID;
    }

  if (entry->type == PNUT_SETTING_TYPE_INTEGER &&
      (value->value.integer < entry->min ||
       value->value.integer > entry->max))
    {
      *code = PNUT_SETTINGS_ERROR_CODE_OUT_OF_RANGE;
      return PNUT_STATUS_INVALID;
    }

  if (entry->type == PNUT_SETTING_TYPE_STRING &&
      strlen(value->value.text) > entry->max_length)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_TOO_LONG;
      return PNUT_STATUS_INVALID;
    }

  if (entry->type == PNUT_SETTING_TYPE_CHOICE &&
      settings_choice_find(entry, value->value.text) < 0)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NOT_A_CHOICE;
      return PNUT_STATUS_INVALID;
    }

  return PNUT_STATUS_OK;
}

/****************************************************************************
 * Name: settings_value_put
 *
 * Description:
 *   Set an entry's value, or its default, from a value that fits.
 *
 * Returned Value:
 *   Whether it changed.
 *
 ****************************************************************************/

static bool settings_value_put(FAR struct settings_entry_s *entry,
                               FAR union settings_val_u *val,
                               FAR const pnut_setting_value_t *value)
{
  bool changed;
  int index;

  switch (entry->type)
    {
      case PNUT_SETTING_TYPE_BOOLEAN:
        changed      = val->boolean != value->value.boolean;
        val->boolean = value->value.boolean;
        return changed;

      case PNUT_SETTING_TYPE_INTEGER:
        changed      = val->integer != value->value.integer;
        val->integer = value->value.integer;
        return changed;

      case PNUT_SETTING_TYPE_STRING:
        changed = strcmp(val->text->text, value->value.text) != 0;
        strlcpy(val->text->text, value->value.text,
                sizeof(val->text->text));
        return changed;

      case PNUT_SETTING_TYPE_CHOICE:
        index       = settings_choice_find(entry, value->value.text);
        changed     = val->choice != index;
        val->choice = (uint8_t)index;
        return changed;

      default:
        return false;
    }
}

/****************************************************************************
 * Name: settings_reset_one
 *
 * Description:
 *   An entry's value back to its default.
 *
 ****************************************************************************/

static bool settings_reset_one(FAR struct settings_store_s *store,
                               FAR struct settings_entry_s *entry)
{
  pnut_setting_value_t def;

  /* A secret has no default: it goes */

  if (entry->type == PNUT_SETTING_TYPE_SECRET)
    {
      if (entry->value.sealed == NULL)
        {
          return false;
        }

      pnut_pool_free(&store->sealed, entry->value.sealed);
      entry->value.sealed = NULL;
      entry->flash        = SETTINGS_FLASH_LACKS;
      return true;
    }

  settings_value_get(entry, &entry->def, &def);
  return settings_value_put(entry, &entry->value, &def);
}

/****************************************************************************
 * Name: settings_flash_move
 *
 * Description:
 *   An owner's write has ended: where the values it had are now.  One set
 *   or dropped meanwhile was not in it.
 *
 ****************************************************************************/

static void settings_flash_move(FAR struct settings_owner_s *owner,
                                uint8_t flash)
{
  FAR struct settings_entry_s *entry;

  for (entry = owner->entries; entry != NULL; entry = entry->next)
    {
      if (entry->flash == SETTINGS_FLASH_WRITING)
        {
          entry->flash = flash;
        }
    }
}

/****************************************************************************
 * Name: settings_ad
 *
 * Description:
 *   A secret's associated data: its owner, a NUL, its key; so that a value
 *   sealed as one setting's does not open as another's.
 *
 ****************************************************************************/

static size_t settings_ad(FAR const char *owner, FAR const char *key,
                          FAR uint8_t *ad)
{
  size_t olen = strnlen(owner, SETTINGS_NAME_MAX);
  size_t klen = strnlen(key, SETTINGS_NAME_MAX);

  memcpy(ad, owner, olen);
  ad[olen] = '\0';
  memcpy(ad + olen + 1, key, klen);
  return olen + 1 + klen;
}

/****************************************************************************
 * Name: settings_seal
 *
 * Description:
 *   A secret's value sealed under Settings' key, with the nonce given.
 *
 ****************************************************************************/

static void settings_seal(FAR struct settings_store_s *store,
                          FAR const char *owner, FAR const char *key,
                          FAR const char *value, size_t len,
                          FAR const uint8_t *nonce,
                          FAR struct settings_sealed_s *out)
{
  uint8_t ad[SETTINGS_AD_MAX];
  unsigned long long clen;
  size_t adlen;

  adlen = settings_ad(owner, key, ad);
  memcpy(out->data, nonce, SETTINGS_NONCE);
  crypto_aead_xchacha20poly1305_ietf_encrypt(out->data + SETTINGS_NONCE,
                                             &clen,
                                             (FAR const uint8_t *)value,
                                             len, ad, adlen, NULL,
                                             out->data, store->key);
  out->len = (uint16_t)(SETTINGS_NONCE + clen);
}

/****************************************************************************
 * Name: settings_open
 *
 * Description:
 *   A sealed value opened into the store's opened buffer, NUL-terminated;
 *   the caller wipes it once done.
 *
 * Returned Value:
 *   Its length; -EAGAIN without a key; -EBADMSG if it does not open.
 *
 ****************************************************************************/

static int settings_open(FAR struct settings_store_s *store,
                         FAR const char *owner, FAR const char *key,
                         FAR const struct settings_sealed_s *in)
{
  uint8_t ad[SETTINGS_AD_MAX];
  unsigned long long mlen;
  size_t adlen;

  if (!store->keyed)
    {
      return -EAGAIN;
    }

  if (in->len <= SETTINGS_SEALED_EXTRA || in->len > SETTINGS_SEALED_MAX)
    {
      return -EBADMSG;
    }

  adlen = settings_ad(owner, key, ad);
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
        (FAR uint8_t *)store->opened, &mlen, NULL,
        in->data + SETTINGS_NONCE, in->len - SETTINGS_NONCE, ad, adlen,
        in->data, store->key) != 0)
    {
      return -EBADMSG;
    }

  store->opened[mlen] = '\0';
  return (int)mlen;
}

/****************************************************************************
 * Name: settings_schema_check
 *
 * Description:
 *   Whether a setting's declaration holds together.  A default left out
 *   is the type's zero (false, 0, empty, the first choice), and must fit
 *   too.
 *
 ****************************************************************************/

static int settings_schema_check(FAR const pnut_setting_t *setting,
                                 FAR uint32_t *code)
{
  FAR const pnut_setting_value_t *def = &setting->default_value;
  bool has = setting->has_default_value;
  pb_size_t i;
  pb_size_t j;

  if (!settings_name_ok(setting->key, false))
    {
      *code = PNUT_SETTINGS_ERROR_CODE_BAD_NAME;
      return PNUT_STATUS_INVALID;
    }

  *code = PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA;

  if (setting->keep_on_reset && setting->type != PNUT_SETTING_TYPE_SECRET)
    {
      return PNUT_STATUS_INVALID;
    }

  switch (setting->type)
    {
      case PNUT_SETTING_TYPE_BOOLEAN:
        if (has && def->which_value != PNUT_SETTING_VALUE_BOOLEAN_TAG)
          {
            return PNUT_STATUS_INVALID;
          }

        break;

      case PNUT_SETTING_TYPE_INTEGER:
        if (setting->min > setting->max ||
            (has && def->which_value != PNUT_SETTING_VALUE_INTEGER_TAG))
          {
            return PNUT_STATUS_INVALID;
          }

        if ((has ? def->value.integer : 0) < setting->min ||
            (has ? def->value.integer : 0) > setting->max)
          {
            return PNUT_STATUS_INVALID;
          }

        break;

      case PNUT_SETTING_TYPE_STRING:
        if (setting->max_length == 0 ||
            setting->max_length > SETTINGS_TEXT_MAX ||
            (has && (def->which_value != PNUT_SETTING_VALUE_TEXT_TAG ||
                     strlen(def->value.text) > setting->max_length)))
          {
            return PNUT_STATUS_INVALID;
          }

        break;

      case PNUT_SETTING_TYPE_CHOICE:
        if (setting->choices_count == 0 ||
            (has && def->which_value != PNUT_SETTING_VALUE_TEXT_TAG))
          {
            return PNUT_STATUS_INVALID;
          }

        for (i = 0; i < setting->choices_count; i++)
          {
            if (setting->choices[i][0] == '\0')
              {
                return PNUT_STATUS_INVALID;
              }

            for (j = 0; j < i; j++)
              {
                if (strcmp(setting->choices[i], setting->choices[j]) == 0)
                  {
                    return PNUT_STATUS_INVALID;
                  }
              }
          }

        if (has)
          {
            for (i = 0; i < setting->choices_count; i++)
              {
                if (strcmp(setting->choices[i], def->value.text) == 0)
                  {
                    break;
                  }
              }

            if (i == setting->choices_count)
              {
                return PNUT_STATUS_INVALID;
              }
          }

        break;

      case PNUT_SETTING_TYPE_SECRET:
        if (setting->max_length == 0 ||
            setting->max_length > SETTINGS_SECRET_MAX || has)
          {
            return PNUT_STATUS_INVALID;
          }

        break;

      default:
        return PNUT_STATUS_INVALID;
    }

  *code = PNUT_SETTINGS_ERROR_CODE_NONE;
  return PNUT_STATUS_OK;
}

/****************************************************************************
 * Name: settings_schema_put
 *
 * Description:
 *   Fill an entry from its declaration, taking its texts and choices from
 *   the reserves the caller made; its value is its default.
 *
 ****************************************************************************/

static void settings_schema_put(FAR struct settings_store_s *store,
                                FAR struct settings_entry_s *entry,
                                FAR const pnut_setting_t *setting)
{
  FAR struct settings_choice_s **link;
  FAR struct settings_choice_s *choice;
  pb_size_t i;

  strlcpy(entry->key, setting->key, sizeof(entry->key));
  strlcpy(entry->label, setting->label, sizeof(entry->label));
  strlcpy(entry->group, setting->group, sizeof(entry->group));
  strlcpy(entry->unit, setting->unit, sizeof(entry->unit));
  entry->type       = setting->type;
  entry->is_public  = setting->is_public;
  entry->max_length = setting->max_length;
  entry->min        = setting->min;
  entry->max        = setting->max;
  entry->declared   = true;

  entry->keep_on_reset = setting->keep_on_reset;

  memset(&entry->value, 0, sizeof(entry->value));
  memset(&entry->def, 0, sizeof(entry->def));

  if (entry->type == PNUT_SETTING_TYPE_STRING)
    {
      entry->value.text = settings_heap_take(&store->texts);
      entry->def.text   = settings_heap_take(&store->texts);
    }

  if (entry->type == PNUT_SETTING_TYPE_CHOICE)
    {
      link = &entry->choices;
      for (i = 0; i < setting->choices_count; i++)
        {
          choice = settings_heap_take(&store->choices);
          strlcpy(choice->name, setting->choices[i], sizeof(choice->name));
          *link = choice;
          link  = &choice->next;
        }

      entry->nchoices = setting->choices_count;
    }

  /* Without a default, the zeroed one stands: false, 0, an empty string
   * (the heap's objects come zeroed), the first choice
   */

  if (setting->has_default_value)
    {
      settings_value_put(entry, &entry->def, &setting->default_value);
    }

  settings_reset_one(store, entry);
}

/****************************************************************************
 * Name: settings_schema_get
 *
 * Description:
 *   An entry's declaration, as it travels.
 *
 ****************************************************************************/

static void settings_schema_get(FAR const struct settings_entry_s *entry,
                                FAR pnut_setting_t *out)
{
  FAR const struct settings_choice_s *choice;

  memset(out, 0, sizeof(*out));
  strlcpy(out->key, entry->key, sizeof(out->key));
  strlcpy(out->label, entry->label, sizeof(out->label));
  strlcpy(out->group, entry->group, sizeof(out->group));
  strlcpy(out->unit, entry->unit, sizeof(out->unit));
  out->type       = entry->type;
  out->is_public  = entry->is_public;
  out->max_length = entry->max_length;
  out->min        = entry->min;
  out->max        = entry->max;

  out->keep_on_reset = entry->keep_on_reset;

  for (choice = entry->choices; choice != NULL; choice = choice->next)
    {
      strlcpy(out->choices[out->choices_count++], choice->name,
              sizeof(out->choices[0]));
    }

  if (entry->type != PNUT_SETTING_TYPE_SECRET)
    {
      out->has_default_value = true;
      settings_value_get(entry, &entry->def, &out->default_value);
    }
}

/****************************************************************************
 * Name: settings_lookup
 *
 * Description:
 *   A request's owner, and its setting when key is not NULL.
 *
 ****************************************************************************/

static int settings_lookup(FAR struct settings_store_s *store,
                           FAR const char *owner, FAR const char *key,
                           FAR struct settings_owner_s **ownerp,
                           FAR struct settings_entry_s **entryp,
                           FAR uint32_t *code)
{
  /* Not before its first schema is whole, and its file read: a change
   * then would be written over the values in its file
   */

  *ownerp = settings_owner_find(store, owner);
  if (*ownerp == NULL)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_UNKNOWN_OWNER;
      return PNUT_STATUS_NOTFOUND;
    }

  if (!(*ownerp)->loaded)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_REGISTERING;
      return PNUT_STATUS_UNAVAILABLE;
    }

  if (key != NULL)
    {
      *entryp = settings_entry_find(*ownerp, key);
      if (*entryp == NULL)
        {
          *code = PNUT_SETTINGS_ERROR_CODE_UNKNOWN_KEY;
          return PNUT_STATUS_NOTFOUND;
        }
    }

  return PNUT_STATUS_OK;
}

/****************************************************************************
 * Name: settings_encode_entries
 *
 * Description:
 *   pnut.SettingsFile's entries, from an owner's values; a secret's go
 *   apart, sealed.
 *
 ****************************************************************************/

static bool settings_encode_entries(FAR pb_ostream_t *stream,
                                    FAR const pb_field_t *field,
                                    FAR void * const *arg)
{
  FAR struct settings_owner_s *owner = *arg;
  FAR struct settings_entry_s *entry = NULL;
  pnut_settings_entry_t out;

  for (entry = owner->entries; entry != NULL; entry = entry->next)
    {
      if (entry->type == PNUT_SETTING_TYPE_SECRET)
        {
          continue;
        }

      memset(&out, 0, sizeof(out));
      strlcpy(out.key, entry->key, sizeof(out.key));
      out.has_value = true;
      settings_value_get(entry, &entry->value, &out.value);

      if (!pb_encode_tag_for_field(stream, field) ||
          !pb_encode_submessage(stream, PNUT_SETTINGS_ENTRY_FIELDS, &out))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: settings_decode_entry
 *
 * Description:
 *   One of pnut.SettingsFile's entries, into the owner's values.
 *
 ****************************************************************************/

static bool settings_decode_entry(FAR pb_istream_t *stream,
                                  FAR const pb_field_t *field,
                                  FAR void **arg)
{
  FAR struct settings_decode_s *ctx = *arg;
  FAR struct settings_entry_s *entry = NULL;
  pnut_settings_entry_t in;
  uint32_t code;

  memset(&in, 0, sizeof(in));
  if (!pb_decode(stream, PNUT_SETTINGS_ENTRY_FIELDS, &in))
    {
      return false;
    }

  entry = settings_entry_find(ctx->owner, in.key);
  if (entry == NULL || !in.has_value ||
      settings_value_check(entry, &in.value, &code) != PNUT_STATUS_OK)
    {
      /* No longer in the schema, or no longer fits it: the file is
       * written again without it
       */

      ctx->owner->dirty = true;
      return true;
    }

  settings_value_put(entry, &entry->value, &in.value);
  return true;
}

/****************************************************************************
 * Name: settings_put_sealed, settings_encode_secrets
 *
 * Description:
 *   pnut.SettingsFile's secrets, sealed as they are kept: each written
 *   from its entry, its size found first by writing it to nothing.
 *
 ****************************************************************************/

static bool settings_put_sealed(FAR pb_ostream_t *stream,
                                FAR const struct settings_entry_s *entry)
{
  return pb_encode_tag(stream, PB_WT_STRING, PNUT_SETTINGS_SEALED_KEY_TAG) &&
         pb_encode_string(stream, (FAR const pb_byte_t *)entry->key,
                          strlen(entry->key)) &&
         pb_encode_tag(stream, PB_WT_STRING,
                       PNUT_SETTINGS_SEALED_SEALED_TAG) &&
         pb_encode_string(stream, entry->value.sealed->data,
                          entry->value.sealed->len);
}

static bool settings_encode_secrets(FAR pb_ostream_t *stream,
                                    FAR const pb_field_t *field,
                                    FAR void * const *arg)
{
  FAR struct settings_owner_s *owner = *arg;
  FAR struct settings_entry_s *entry;
  pb_ostream_t sizing = PB_OSTREAM_SIZING;

  for (entry = owner->entries; entry != NULL; entry = entry->next)
    {
      if (entry->type != PNUT_SETTING_TYPE_SECRET ||
          entry->value.sealed == NULL)
        {
          continue;
        }

      sizing.bytes_written = 0;
      if (!settings_put_sealed(&sizing, entry) ||
          !pb_encode_tag_for_field(stream, field) ||
          !pb_encode_varint(stream, sizing.bytes_written) ||
          !settings_put_sealed(stream, entry))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: settings_decode_secret
 *
 * Description:
 *   One of pnut.SettingsFile's secrets, read field by field into a sealed
 *   value from the pool.  One no longer declared a secret, longer than its
 *   declaration allows, without room, or that does not open under the key
 *   is dropped, and the file written again without it.  Without a key,
 *   it is kept as it is, unopened.
 *
 ****************************************************************************/

static bool settings_decode_secret(FAR pb_istream_t *stream,
                                   FAR const pb_field_t *field,
                                   FAR void **arg)
{
  FAR struct settings_decode_s *ctx = *arg;
  FAR struct settings_store_s *store = ctx->store;
  FAR struct settings_entry_s *entry;
  FAR struct settings_sealed_s *sealed;
  char key[SETTINGS_NAME_MAX + 1];
  pb_wire_type_t type;
  pb_istream_t sub;
  uint32_t tag;
  size_t n;
  bool fits = true;
  bool eof;
  bool ok;

  key[0] = '\0';
  sealed = pnut_pool_alloc(&store->sealed);

  while (stream->bytes_left > 0)
    {
      if (!pb_decode_tag(stream, &type, &tag, &eof))
        {
          goto errout;
        }

      if (type != PB_WT_STRING ||
          (tag != PNUT_SETTINGS_SEALED_KEY_TAG &&
           tag != PNUT_SETTINGS_SEALED_SEALED_TAG))
        {
          if (!pb_skip_field(stream, type))
            {
              goto errout;
            }

          continue;
        }

      if (!pb_make_string_substream(stream, &sub))
        {
          goto errout;
        }

      n = sub.bytes_left;
      if (tag == PNUT_SETTINGS_SEALED_KEY_TAG && n < sizeof(key))
        {
          ok     = pb_read(&sub, (FAR pb_byte_t *)key, n);
          key[n] = '\0';
        }
      else if (tag == PNUT_SETTINGS_SEALED_SEALED_TAG && sealed != NULL &&
               n <= sizeof(sealed->data))
        {
          ok          = pb_read(&sub, sealed->data, n);
          sealed->len = (uint16_t)n;
        }
      else
        {
          ok   = pb_read(&sub, NULL, n);
          fits = false;
        }

      if (!pb_close_string_substream(stream, &sub) || !ok)
        {
          goto errout;
        }
    }

  entry = settings_entry_find(ctx->owner, key);
  if (sealed == NULL)
    {
      store->dropped++;
    }
  else if (!fits || entry == NULL ||
           entry->type != PNUT_SETTING_TYPE_SECRET ||
           sealed->len <= SETTINGS_SEALED_EXTRA ||
           sealed->len - SETTINGS_SEALED_EXTRA > entry->max_length)
    {
      /* No longer in the schema as it was */
    }
  else if (store->keyed &&
           settings_open(store, ctx->owner->name, entry->key, sealed) < 0)
    {
      store->dropped++;
    }
  else
    {
      sodium_memzero(store->opened, sizeof(store->opened));
      pnut_pool_free(&store->sealed, entry->value.sealed);
      entry->value.sealed = sealed;
      return true;
    }

  pnut_pool_free(&store->sealed, sealed);
  ctx->owner->dirty = true;
  return true;

errout:
  pnut_pool_free(&store->sealed, sealed);
  return false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int settings_store_init(FAR struct settings_store_s *store,
                        FAR const struct settings_limits_s *limits)
{
  int ret;

  memset(store, 0, sizeof(*store));

  store->owners = calloc(limits->owners, sizeof(struct settings_owner_s));
  if (store->owners == NULL)
    {
      return -ENOMEM;
    }

  store->nowners       = limits->owners;
  store->per_owner     = limits->per_owner;
  store->entries.size  = sizeof(struct settings_entry_s);
  store->texts.size    = sizeof(struct settings_text_s);
  store->choices.size  = sizeof(struct settings_choice_s);

  ret = pnut_pool_init(&store->sealed, sizeof(struct settings_sealed_s),
                       limits->secrets);
  if (ret < 0)
    {
      settings_store_deinit(store);
    }

  return ret;
}

void settings_store_deinit(FAR struct settings_store_s *store)
{
  FAR struct settings_entry_s *entry;
  uint8_t k;

  sodium_memzero(store->key, sizeof(store->key));
  sodium_memzero(store->opened, sizeof(store->opened));
  store->keyed = false;

  /* Every owner's settings back to the heap, a secret's value to its
   * pool first
   */

  for (k = 0; store->owners != NULL && k < store->nowners; k++)
    {
      while (store->owners[k].entries != NULL)
        {
          entry = store->owners[k].entries;
          store->owners[k].entries = entry->next;
          settings_entry_release(store, entry);
          settings_heap_give(&store->entries, entry);
        }
    }

  pnut_pool_deinit(&store->sealed);
  free(store->owners);
  store->owners  = NULL;
  store->nowners = 0;
}

int settings_store_register(FAR struct settings_store_s *store,
                            FAR const pnut_settings_register_request_t *in,
                            FAR bool *loadp, FAR const char **keyp,
                            FAR uint32_t *code)
{
  FAR struct settings_entry_s *found[SETTINGS_PAGE_MAX];
  FAR struct settings_entry_s **link;
  FAR struct settings_entry_s *entry = NULL;
  FAR struct settings_owner_s *owner;
  pnut_setting_value_t olds[SETTINGS_PAGE_MAX];
  FAR struct settings_sealed_s *sealed[SETTINGS_PAGE_MAX];
  pnut_setting_value_t over;
  bool kept[SETTINGS_PAGE_MAX];
  int nentries = 0;
  int ntexts = 0;
  int nchoices = 0;
  pb_size_t i;
  pb_size_t j;
  uint8_t k;
  int ret;

  *loadp = false;
  *keyp  = NULL;
  *code  = PNUT_SETTINGS_ERROR_CODE_NONE;

  if (!settings_name_ok(in->owner, true))
    {
      *code = PNUT_SETTINGS_ERROR_CODE_BAD_NAME;
      return PNUT_STATUS_INVALID;
    }

  /* A schema whose first page came and whose last never did holds its
   * owner's place until that owner registers again: owners are not
   * checked yet, so nobody else names it (RFC 0006 comes with that)
   */

  owner = settings_owner_find(store, in->owner);
  if (owner != NULL && owner->loading)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_REGISTERING;
      return PNUT_STATUS_UNAVAILABLE;
    }

  if (!in->first && (owner == NULL || !owner->registering))
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NOT_REGISTERING;
      return PNUT_STATUS_INVALID;
    }

  /* The page whole, before anything changes: each declaration, and room
   * for what it takes beyond what the declaration it replaces gives back
   */

  for (i = 0; i < in->settings_count; i++)
    {
      FAR const pnut_setting_t *setting = &in->settings[i];

      *keyp = setting->key;
      ret   = settings_schema_check(setting, code);
      if (ret != PNUT_STATUS_OK)
        {
          return ret;
        }

      for (j = 0; j < i; j++)
        {
          if (strcmp(in->settings[j].key, setting->key) == 0)
            {
              *code = PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA;
              return PNUT_STATUS_INVALID;
            }
        }

      found[i] = owner != NULL ? settings_entry_find(owner, setting->key) :
                                 NULL;
      if (found[i] != NULL && found[i]->declared && !in->first)
        {
          *code = PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA;
          return PNUT_STATUS_INVALID;
        }

      /* The texts and choices a declaration replaces go back to the heap
       * before the new ones are taken: what it takes is reserved whole
       */

      if (found[i] == NULL)
        {
          nentries++;
        }

      ntexts   += setting->type == PNUT_SETTING_TYPE_STRING ? 2 : 0;
      nchoices += setting->type == PNUT_SETTING_TYPE_CHOICE ?
                  setting->choices_count : 0;
    }

  *keyp = NULL;

  if (owner == NULL)
    {
      for (k = 0; k < store->nowners && owner == NULL; k++)
        {
          if (store->owners[k].name[0] == '\0')
            {
              owner = &store->owners[k];
            }
        }
    }

  /* What the last page will drop is not counted: an owner at its limit
   * renames its settings by registering an empty schema first.  What the
   * page takes is reserved whole first, so that it never stops half done
   */

  if (owner == NULL || owner->count + nentries > store->per_owner ||
      settings_heap_reserve(&store->entries, nentries) < 0 ||
      settings_heap_reserve(&store->texts, ntexts) < 0 ||
      settings_heap_reserve(&store->choices, nchoices) < 0)
    {
      settings_heap_unreserve(&store->entries);
      settings_heap_unreserve(&store->texts);
      settings_heap_unreserve(&store->choices);
      *code = PNUT_SETTINGS_ERROR_CODE_FULL;
      return PNUT_STATUS_BUSY;
    }

  /* The first page starts the schema afresh */

  if (owner->name[0] == '\0')
    {
      strlcpy(owner->name, in->owner, sizeof(owner->name));
    }

  if (in->first)
    {
      for (entry = owner->entries; entry != NULL; entry = entry->next)
        {
          entry->declared = false;
        }

      owner->registering = true;
    }

  /* What the declarations replaced give back first, their values kept
   * aside, so that the new ones find the room counted above
   */

  for (i = 0; i < in->settings_count; i++)
    {
      kept[i]   = false;
      sealed[i] = NULL;
      if (found[i] != NULL &&
          found[i]->type == in->settings[i].type &&
          found[i]->type != PNUT_SETTING_TYPE_SECRET)
        {
          settings_value_get(found[i], &found[i]->value, &olds[i]);
          kept[i] = true;
        }

      /* A secret still a secret: its sealed value, if any, taken aside,
       * so that the release below does not give it back
       */

      if (found[i] != NULL &&
          found[i]->type == PNUT_SETTING_TYPE_SECRET &&
          in->settings[i].type == PNUT_SETTING_TYPE_SECRET)
        {
          sealed[i] = found[i]->value.sealed;
          found[i]->value.sealed = NULL;
          kept[i] = true;
        }

      if (found[i] != NULL)
        {
          settings_entry_release(store, found[i]);
        }
    }

  for (i = 0; i < in->settings_count; i++)
    {
      uint32_t unused;

      entry = found[i];
      if (entry == NULL)
        {
          entry = settings_heap_take(&store->entries);
          strlcpy(entry->key, in->settings[i].key, sizeof(entry->key));
          settings_entry_insert(owner, entry);
          owner->count++;
        }

      settings_schema_put(store, entry, &in->settings[i]);

      /* The target's default instead of the schema's, if it fits */

      if (store->defaults != NULL &&
          entry->type != PNUT_SETTING_TYPE_SECRET &&
          store->defaults(store->defaults_arg, owner->name, entry->key,
                          &over) &&
          settings_value_check(entry, &over, &unused) == PNUT_STATUS_OK)
        {
          settings_value_put(entry, &entry->def, &over);
          settings_reset_one(store, entry);
        }

      /* A value the new declaration still allows is kept: a secret's if
       * it is no longer than the new longest
       */

      if (kept[i] && entry->type == PNUT_SETTING_TYPE_SECRET)
        {
          if (sealed[i] == NULL ||
              sealed[i]->len - SETTINGS_SEALED_EXTRA <= entry->max_length)
            {
              entry->value.sealed = sealed[i];
            }
          else
            {
              pnut_pool_free(&store->sealed, sealed[i]);
              entry->flash  = SETTINGS_FLASH_DROPPED;
              owner->dirty |= owner->loaded;
            }
        }
      else if (kept[i] &&
               settings_value_check(entry, &olds[i], &unused) ==
               PNUT_STATUS_OK)
        {
          settings_value_put(entry, &entry->value, &olds[i]);
        }
      else if (found[i] != NULL && owner->loaded)
        {
          owner->dirty = true;
        }
    }

  /* The last page drops what was not declared again */

  if (in->last)
    {
      link = &owner->entries;
      while (*link != NULL)
        {
          entry = *link;
          if (entry->declared)
            {
              link = &entry->next;
              continue;
            }

          *link = entry->next;
          settings_entry_release(store, entry);
          settings_heap_give(&store->entries, entry);
          owner->count--;
          if (owner->loaded)
            {
              owner->dirty = true;
            }
        }

      owner->registering = false;
      owner->loading     = !owner->loaded;
      *loadp             = owner->loading;
    }

  return PNUT_STATUS_OK;
}

int settings_store_get(FAR struct settings_store_s *store,
                       FAR const char *owner, FAR const char *key, bool all,
                       FAR pnut_setting_value_t *out, FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  int ret;

  ret = settings_lookup(store, owner, key, &o, &entry, code);
  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  if (!all && !entry->is_public)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_DENIED;
      return PNUT_STATUS_DENIED;
    }

  if (entry->type == PNUT_SETTING_TYPE_SECRET)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_SECRET;
      return PNUT_STATUS_UNAVAILABLE;
    }

  settings_value_get(entry, &entry->value, out);
  return PNUT_STATUS_OK;
}

int settings_store_set(FAR struct settings_store_s *store,
                       FAR const char *owner, FAR const char *key,
                       FAR const pnut_setting_value_t *value,
                       FAR bool *changedp, FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  int ret;

  *changedp = false;

  ret = settings_lookup(store, owner, key, &o, &entry, code);
  if (ret == PNUT_STATUS_OK)
    {
      ret = settings_value_check(entry, value, code);
    }

  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  *changedp = settings_value_put(entry, &entry->value, value);
  o->dirty |= *changedp;
  return PNUT_STATUS_OK;
}

int settings_store_reset(FAR struct settings_store_s *store,
                         FAR const char *owner, FAR const char *key,
                         FAR bool *changedp, FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  int ret;

  *changedp = false;

  ret = settings_lookup(store, owner, key[0] != '\0' ? key : NULL, &o,
                        &entry, code);
  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  /* A secret declared to stay is no part of a reset; asked for by its own
   * key, that is said, rather than done as if it were gone
   */

  if (key[0] != '\0')
    {
      if (entry->keep_on_reset)
        {
          *code = PNUT_SETTINGS_ERROR_CODE_KEPT;
          return PNUT_STATUS_INVALID;
        }

      *changedp = settings_reset_one(store, entry);
    }
  else
    {
      for (entry = o->entries; entry != NULL; entry = entry->next)
        {
          if (!entry->keep_on_reset)
            {
              *changedp |= settings_reset_one(store, entry);
            }
        }
    }

  o->dirty |= *changedp;
  return PNUT_STATUS_OK;
}

void settings_store_key(FAR struct settings_store_s *store,
                        FAR const uint8_t *key)
{
  memcpy(store->key, key, sizeof(store->key));
  store->keyed = true;
}

int settings_store_get_secret(FAR struct settings_store_s *store,
                              FAR const char *owner, FAR const char *key,
                              FAR char *out, size_t size,
                              FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  int ret;

  if (size == 0)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NONE;
      return PNUT_STATUS_INVALID;
    }

  out[0] = '\0';

  ret = settings_lookup(store, owner, key, &o, &entry, code);
  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  if (entry->type != PNUT_SETTING_TYPE_SECRET)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE;
      return PNUT_STATUS_INVALID;
    }

  if (entry->value.sealed == NULL)
    {
      return PNUT_STATUS_OK;
    }

  ret = settings_open(store, o->name, entry->key, entry->value.sealed);
  if (ret == -EAGAIN)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NO_KEY;
      return PNUT_STATUS_UNAVAILABLE;
    }
  else if (ret < 0)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NONE;
      return PNUT_STATUS_INTERNAL;
    }

  strlcpy(out, store->opened, size);
  sodium_memzero(store->opened, sizeof(store->opened));
  return PNUT_STATUS_OK;
}

int settings_store_set_secret(FAR struct settings_store_s *store,
                              FAR const char *owner, FAR const char *key,
                              FAR const char *value, FAR bool *changedp,
                              FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  FAR struct settings_sealed_s *sealed;
  uint8_t nonce[SETTINGS_NONCE];
  size_t len;
  bool same;
  int ret;

  *changedp = false;

  ret = settings_lookup(store, owner, key, &o, &entry, code);
  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  if (entry->type != PNUT_SETTING_TYPE_SECRET)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE;
      return PNUT_STATUS_INVALID;
    }

  len = strnlen(value, SETTINGS_SECRET_MAX + 1);
  if (len > entry->max_length)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_TOO_LONG;
      return PNUT_STATUS_INVALID;
    }

  if (entry->keep_on_reset && o->held)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NONE;
      return PNUT_STATUS_INTERNAL;
    }

  /* Empty: removed */

  if (len == 0)
    {
      *changedp = settings_reset_one(store, entry);
      o->dirty |= *changedp;
      return PNUT_STATUS_OK;
    }

  /* The same as before: nothing to write */

  if (entry->value.sealed != NULL)
    {
      ret  = settings_open(store, o->name, entry->key, entry->value.sealed);
      same = ret >= 0 && (size_t)ret == len &&
             sodium_memcmp(store->opened, value, len) == 0;
      sodium_memzero(store->opened, sizeof(store->opened));
      if (same)
        {
          return PNUT_STATUS_OK;
        }
    }

  /* The nonce first: nothing is lost if there is none */

  if (!store->keyed || store->random == NULL ||
      store->random(store->random_arg, nonce, sizeof(nonce)) < 0)
    {
      *code = PNUT_SETTINGS_ERROR_CODE_NO_KEY;
      return PNUT_STATUS_UNAVAILABLE;
    }

  sealed = entry->value.sealed;
  if (sealed == NULL)
    {
      sealed = pnut_pool_alloc(&store->sealed);
      if (sealed == NULL)
        {
          *code = PNUT_SETTINGS_ERROR_CODE_FULL;
          return PNUT_STATUS_BUSY;
        }
    }

  settings_seal(store, o->name, entry->key, value, len, nonce, sealed);
  entry->value.sealed = sealed;
  entry->flash        = SETTINGS_FLASH_LACKS;
  *changedp = true;
  o->dirty  = true;
  return PNUT_STATUS_OK;
}

bool settings_store_seals(FAR struct settings_store_s *store,
                          FAR const char *owner, FAR const char *key)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);
  FAR struct settings_entry_s *entry;

  entry = o != NULL ? settings_entry_find(o, key) : NULL;
  return entry != NULL && entry->keep_on_reset;
}

int settings_store_list(FAR struct settings_store_s *store,
                        FAR const char *owner, FAR const char *after,
                        bool all, FAR pnut_settings_values_t *out,
                        FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  FAR pnut_settings_entry_t *item;
  int ret;

  memset(out, 0, sizeof(*out));

  ret = settings_lookup(store, owner, NULL, &o, NULL, code);
  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  for (entry = o->entries; entry != NULL; entry = entry->next)
    {
      if ((after[0] != '\0' && strcmp(entry->key, after) <= 0) ||
          (!all && !entry->is_public))
        {
          continue;
        }

      if (out->entries_count == SETTINGS_LIST_MAX)
        {
          out->more = true;
          break;
        }

      item = &out->entries[out->entries_count++];
      strlcpy(item->key, entry->key, sizeof(item->key));
      item->keep_on_reset = entry->keep_on_reset;
      if (entry->type != PNUT_SETTING_TYPE_SECRET)
        {
          item->has_value = true;
          settings_value_get(entry, &entry->value, &item->value);
        }
    }

  return PNUT_STATUS_OK;
}

int settings_store_describe(FAR struct settings_store_s *store,
                            FAR const char *owner, FAR const char *after,
                            bool all, FAR pnut_settings_schema_t *out,
                            FAR uint32_t *code)
{
  FAR struct settings_owner_s *o;
  FAR struct settings_entry_s *entry = NULL;
  int ret;

  memset(out, 0, sizeof(*out));

  ret = settings_lookup(store, owner, NULL, &o, NULL, code);
  if (ret != PNUT_STATUS_OK)
    {
      return ret;
    }

  for (entry = o->entries; entry != NULL; entry = entry->next)
    {
      if ((after[0] != '\0' && strcmp(entry->key, after) <= 0) ||
          (!all && !entry->is_public))
        {
          continue;
        }

      if (out->settings_count == SETTINGS_DESCRIBE_MAX)
        {
          out->more = true;
          break;
        }

      settings_schema_get(entry, &out->settings[out->settings_count++]);
    }

  return PNUT_STATUS_OK;
}

FAR const char *settings_store_dirty(FAR struct settings_store_s *store,
                                     uint64_t now)
{
  FAR struct settings_owner_s *owner;
  uint8_t i;

  for (i = 0; i < store->nowners; i++)
    {
      owner = &store->owners[(store->cursor + i) % store->nowners];
      if (owner->name[0] != '\0' && owner->dirty && owner->loaded &&
          !owner->held && owner->retry <= now)
        {
          return owner->name;
        }
    }

  return NULL;
}

int settings_store_flash(FAR struct settings_store_s *store,
                         FAR const char *owner, FAR const char *key)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);
  FAR struct settings_entry_s *entry;

  entry = o != NULL ? settings_entry_find(o, key) : NULL;
  return entry != NULL && entry->type == PNUT_SETTING_TYPE_SECRET ?
         entry->flash : SETTINGS_FLASH_DROPPED;
}

int64_t settings_store_due(FAR struct settings_store_s *store, uint64_t now)
{
  FAR struct settings_owner_s *owner;
  int64_t due = -1;
  int64_t wait;
  uint8_t i;

  for (i = 0; i < store->nowners; i++)
    {
      owner = &store->owners[i];
      if (owner->name[0] == '\0' || !owner->dirty || !owner->loaded ||
          owner->held)
        {
          continue;
        }

      wait = owner->retry > now ? (int64_t)(owner->retry - now) : 0;
      if (due < 0 || wait < due)
        {
          due = wait;
        }
    }

  return due;
}

unsigned int settings_store_failed(FAR struct settings_store_s *store,
                                   FAR const char *owner, uint64_t now,
                                   uint32_t delay)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);
  uint64_t wait = delay;
  uint8_t i;

  if (o == NULL)
    {
      return 0;
    }

  if (o->failures < UINT8_MAX)
    {
      o->failures++;
    }

  for (i = 1; i < o->failures && wait < SETTINGS_BACKOFF_MAX; i++)
    {
      wait *= 2;
    }

  settings_flash_move(o, SETTINGS_FLASH_LACKS);
  o->dirty = true;
  o->retry = now + (wait < SETTINGS_BACKOFF_MAX ? wait :
                                                  SETTINGS_BACKOFF_MAX);
  return o->failures;
}

void settings_store_written(FAR struct settings_store_s *store,
                            FAR const char *owner)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);

  if (o != NULL)
    {
      settings_flash_move(o, SETTINGS_FLASH_HAS);
      o->failures = 0;
      o->retry    = 0;
    }
}

void settings_store_loaded(FAR struct settings_store_s *store,
                           FAR const char *owner)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);

  if (o != NULL)
    {
      o->loading = false;
      o->loaded  = true;
    }
}

void settings_store_hold(FAR struct settings_store_s *store,
                         FAR const char *owner)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);

  if (o != NULL)
    {
      o->held = true;
    }
}

void settings_store_touch(FAR struct settings_store_s *store,
                          FAR const char *owner)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);

  if (o != NULL)
    {
      o->dirty = true;
    }
}

bool settings_store_encode(FAR struct settings_store_s *store,
                           FAR const char *owner,
                           FAR pb_ostream_t *stream)
{
  FAR struct settings_owner_s *o = settings_owner_find(store, owner);
  FAR struct settings_entry_s *entry;
  pnut_settings_file_t file;

  if (o == NULL)
    {
      return false;
    }

  store->cursor = (o - store->owners + 1) % store->nowners;

  memset(&file, 0, sizeof(file));
  file.entries.funcs.encode = settings_encode_entries;
  file.entries.arg          = o;
  file.secrets.funcs.encode = settings_encode_secrets;
  file.secrets.arg          = o;

  if (!pb_encode(stream, PNUT_SETTINGS_FILE_FIELDS, &file))
    {
      return false;
    }

  for (entry = o->entries; entry != NULL; entry = entry->next)
    {
      if (entry->flash != SETTINGS_FLASH_HAS)
        {
          entry->flash = SETTINGS_FLASH_WRITING;
        }
    }

  o->dirty = false;
  return true;
}

bool settings_store_decode(FAR struct settings_store_s *store,
                           FAR const char *owner, FAR pb_istream_t *stream)
{
  struct settings_decode_s ctx;
  pnut_settings_file_t file;

  ctx.store = store;
  ctx.owner = settings_owner_find(store, owner);
  if (ctx.owner == NULL)
    {
      return false;
    }

  memset(&file, 0, sizeof(file));
  file.entries.funcs.decode = settings_decode_entry;
  file.entries.arg          = &ctx;
  file.secrets.funcs.decode = settings_decode_secret;
  file.secrets.arg          = &ctx;

  return pb_decode(stream, PNUT_SETTINGS_FILE_FIELDS, &file);
}
