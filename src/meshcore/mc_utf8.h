/****************************************************************************
 * pnut-os/src/meshcore/mc_utf8.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's own rules for UTF-8, which decide whether its nodes take a
 * text, and where they cut a name.  mc_utf8.c is ported from MeshCore, and
 * has its licence; nothing else here holds any of its code.
 */

#ifndef __PNUT_OS_MESHCORE_MC_UTF8_H
#define __PNUT_OS_MESHCORE_MC_UTF8_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_utf8_text
 *
 * Description:
 *   Whether a node takes these len bytes as a direct message's text and all
 *   that follows it: characters up to the first zero, then zeros alone, but
 *   that the byte right after the first may be a try's number, 4 to 254.
 *   No control character but tab and the two of a new line; DEL passes.
 *
 *   The rules are not those of strict UTF-8: surrogates, forms of 3 or 4
 *   bytes that are too long, and what is over U+10FFFF pass.  So a text that
 *   passes is not yet one to show (mc_text_clean()).
 *
 ****************************************************************************/

bool mc_utf8_text(FAR const uint8_t *data, size_t len);

/****************************************************************************
 * Name: mc_utf8_prefix
 *
 * Description:
 *   How many of the text's first max bytes are whole characters of strict
 *   UTF-8, up to a zero or the first that is none.  Control characters
 *   count as characters.  No byte past max is read, so the text needs no
 *   zero at its end.
 *
 ****************************************************************************/

size_t mc_utf8_prefix(FAR const char *text, size_t max);

#endif /* __PNUT_OS_MESHCORE_MC_UTF8_H */
