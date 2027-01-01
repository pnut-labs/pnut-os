/****************************************************************************
 * pnut-os/src/lib/include/pnut/name.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_NAME_H
#define __PNUT_OS_LIB_PNUT_NAME_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/****************************************************************************
 * Name: pnut_name_readable
 *
 * Description:
 *   Whether a name shows, and shows all that is in it: for one that a
 *   stranger may have chosen, such as a channel's in a link, before it is
 *   taken.  One that does not hold is refused, not put right: the owner is
 *   asked to agree to what they can see.
 *
 *   Not readable are:
 *
 *   - what is no valid UTF-8, and a name with nothing in it;
 *   - one that begins or ends with a space of any kind (category Zs), or
 *     with a character that leaves no mark either (U+2800, U+1D159); so
 *     also one of spaces alone.  Nobody sees them there, and two names
 *     would look the same.  A caller that leaves out the spaces around
 *     what was typed does it before;
 *   - one with a character that is not seen, or that turns the direction of
 *     the writing, by the Unicode character database (15.1): the control
 *     characters and both separators (categories Cc, Zl, Zp); the format
 *     characters (Cf) but for the few that are drawn, Arabic's number signs
 *     among them (Prepended_Concatenation_Mark); and all others of
 *     Default_Ignorable_Code_Point.
 *
 *   A name in any script is readable, one written from right to left too:
 *   its letters turn the writing by themselves.  Four of the characters
 *   above are taken where they belong, and there alone:
 *
 *   - the zero width non-joiner and joiner (U+200C, U+200D) in words, by
 *     the rule for the names of the Internet (RFC 5892, Appendix A.1 and
 *     A.2), but within one script.  Both right after a virama that follows
 *     a letter of its script, with signs of that script between them or
 *     not, as India's scripts use them; a name may look the same there
 *     without.  The non-joiner also between two letters that would join, as
 *     Persian is spelled; marks may stand between, but for those of scripts
 *     whose letters never join.  Scripts are told apart by their places in
 *     Unicode: a few that share one count as one script, such as Arabic,
 *     Syriac, N'Ko and Mandaic;
 *   - the joiner between two emoji, and a variation selector (U+FE0E,
 *     U+FE0F) right after one, or in a keycap.
 *
 *   So these are refused, though some write them: a joiner before a virama
 *   (Bengali, Odia, Kannada, Telugu) or after a letter without one
 *   (Marathi); a non-joiner at the end of an Arabic word, or after a letter
 *   that joins to none after it (reh); Mongolian's variation selectors and
 *   vowel separator; and the three flags that are made of tags (England,
 *   Scotland, Wales).
 *
 *   An emoji here is any character of Extended_Pictographic, the copyright
 *   sign too, and any two may be joined.  Whether Unicode has a picture for
 *   the two together is not looked at: where it has none, there is a joiner
 *   in the name that nobody sees.
 *
 *   It does not say that a font has the letters, nor that no other name
 *   looks the same: between letters, spaces of any kind and number are
 *   taken.  How long a name may be is the caller's to look at.
 *
 ****************************************************************************/

bool pnut_name_readable(FAR const char *name);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_NAME_H */
