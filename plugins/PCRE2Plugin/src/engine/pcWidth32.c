/* pcWidth32.c -- the width-generic engine (pcWidth.inc) for the 32-bit
 * library of PCRE2: the functions pc_w32_*, used for the codes of modes
 * 2 (wide) and 3 (UTF-32): WideStrings, WideSymbols, WordArrays.
 */

#define PCRE2_CODE_UNIT_WIDTH 32
#ifndef PCRE2_STATIC
# define PCRE2_STATIC	/* never dllimport: the libraries are linked in statically */
#endif

#include "pcre2.h"
#include "pcPrivate.h"

#define PC_W 32
#define PC_WFN(name) pc_w32_##name

#include "pcWidth.inc"
