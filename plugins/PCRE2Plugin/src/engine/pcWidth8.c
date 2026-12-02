/* pcWidth8.c -- the width-generic engine (pcWidth.inc) for the 8-bit
 * library of PCRE2: the functions pc_w8_*, used for the codes of modes
 * 0 (Latin-1) and 1 (UTF-8): ByteStrings, ByteSymbols, ByteArrays.
 */

#define PCRE2_CODE_UNIT_WIDTH 8
#ifndef PCRE2_STATIC
# define PCRE2_STATIC	/* never dllimport: the libraries are linked in statically */
#endif

#include "pcre2.h"
#include "pcPrivate.h"

#define PC_W 8
#define PC_WFN(name) pc_w8_##name

#include "pcWidth.inc"
