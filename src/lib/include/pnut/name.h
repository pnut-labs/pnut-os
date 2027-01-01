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

/****************************************************************************
 * Name: pnut_name_same
 *
 * Description:
 *   Whether two names are the same to somebody who writes them: with the
 *   spaces around them left out, tabs and new lines too, and a capital the
 *   same as its small letter.  "Rowan", "rowan" and "ROWAN " are one name.
 *   For a name that a stranger sent beside one of the owner's own, or one
 *   typed beside one that is there.
 *
 *   Capitals are known of every letter that the system's fonts have: Latin
 *   up to U+017F, its letters with accents too, and Cyrillic from U+0400 to
 *   U+045F, with U+0490 and U+0491.  The letters i, with its dot and
 *   without, and both of their capitals are one letter, since which is whose
 *   capital is another thing in Turkish; the German sharp s is "ss", as in
 *   capitals.  All other letters are the same only as they are: those of
 *   other scripts, Greek among them, and Cyrillic's others, such as
 *   Kazakh's and Tatar's own.
 *
 *   Nothing else is left out or put right:
 *
 *   - an accent counts: "Lucja" is another name than one with a stroke
 *     through its L.  An accent that is a character of its own, after its
 *     letter, is another than the letter that has it, though both may be
 *     drawn alike;
 *   - a space between two words counts, and so does its kind;
 *   - letters are compared, not their looks: a Cyrillic letter in a Latin
 *     name makes another name, and so does a character that is not seen
 *     (pnut_name_readable()).  That two names are not the same does not say
 *     that the owner can tell them apart, and that they are the same says
 *     nothing of whose they are.
 *
 *   Bytes that are no UTF-8 are the same as the same bytes.
 *
 * Returned Value:
 *   Whether they are the same; false where either has nothing in it, or
 *   spaces alone: two that have no name do not share one.
 *
 ****************************************************************************/

bool pnut_name_same(FAR const char *a, FAR const char *b);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_NAME_H */
