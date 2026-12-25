/****************************************************************************
 * pnut-os/src/ui/pictures.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_PICTURES_H
#define __PNUT_OS_UI_PICTURES_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "manifest.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A set's file (tools/mkpictures.py makes it): PICTURES_MAGIC, the cells'
 * side in pixels, how many cells, two zeros; then the cells one after the
 * other, each its rows from the top, each row 4 pixels a byte, the first
 * in the top bits, filled up to a whole byte.
 */

#define PICTURES_MAGIC     "PIC1"
#define PICTURES_HEAD      8
#define PICTURES_SIZE_MIN  2      /* A cell's side */
#define PICTURES_SIZE_MAX  64
#define PICTURES_ROW(side) (((side) + 3) / 4)

/* Sets kept at once: as many as a manifest names, so that no Board of one
 * app's reads a file again, whichever it draws from
 */

#define PICTURES_KEPT \
  ((int)(sizeof(((FAR pnut_app_manifest_t *)0)->pictures) / \
         sizeof(((FAR pnut_app_manifest_t *)0)->pictures[0])))

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A pixel of a picture: what is behind it shows, paper, ink; no other */

enum pictures_pixel_e
{
  PICTURES_CLEAR = 0,
  PICTURES_PAPER,
  PICTURES_INK
};

/* A set of an app's, as its manifest names it (RFC 0037); cells NULL when
 * its file is missing or damaged, so that none is drawn
 */

struct pictures_s
{
  char app[MANIFEST_ID_MAX + 1];
  pnut_app_pictures_t set;
  FAR uint8_t *cells;             /* The file's, after its head */
  int error;                      /* Why there are none: a negated errno */
  uint8_t users;                  /* Boards that draw from it */
  bool stale;                     /* Its app is gone: freed when unused */
};

/* The sets an app's manifest names, read from it once: those of the app
 * that asked last
 */

struct pictures_list_s
{
  char app[MANIFEST_ID_MAX + 1];
  uint8_t count;
  pnut_app_pictures_t sets[PICTURES_KEPT];
};

struct pictures_cache_s
{
  FAR struct pictures_s *kept[PICTURES_KEPT];     /* The newest first */
  FAR struct pictures_list_s *list;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Whether the app id's manifest, in the folder apps, lists a set of that
 * name: 0; -ENOENT for one it does not, or with no manifest; another error
 * when it cannot be read for now (out of memory, or of descriptors), to be
 * asked again.  The manifest is read at an app's first question alone, and
 * no set's file is.
 */

int pictures_listed(FAR struct pictures_cache_s *cache, FAR const char *apps,
                    FAR const char *id, FAR const char *name);

/* The set name of the app id: kept from before, or read now, its file from
 * <files>/<id>.  Read once: one with a file missing or damaged is given all
 * the same, without pictures, and its file not tried again while it is
 * kept; *fresh tells the caller, who logs it, that it was read now.  Let go
 * with pictures_put().  pictures_listed()'s errors, the file's for now too.
 */

int pictures_get(FAR struct pictures_cache_s *cache, FAR const char *apps,
                 FAR const char *files, FAR const char *id,
                 FAR const char *name, FAR struct pictures_s **set,
                 FAR bool *fresh);
void pictures_put(FAR struct pictures_s *set);

/* An app is gone, or every app (NULL): what its manifest listed forgotten,
 * its sets freed, those in use once let go
 */

void pictures_forget(FAR struct pictures_cache_s *cache, FAR const char *id);

/* The cell a letter names, from 0; -1 for none.  A cell's pixel. */

int pictures_cell(FAR const struct pictures_s *set, char letter);
int pictures_pixel(FAR const struct pictures_s *set, int cell, int x,
                   int y);

#endif /* __PNUT_OS_UI_PICTURES_H */
