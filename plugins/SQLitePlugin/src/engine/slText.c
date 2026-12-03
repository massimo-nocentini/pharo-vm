/* slText.c -- UTF-8 encode, scan, decode, validate and count (SPEC 3.11) of
 * the SQLitePlugin's engine. Filled by work package 2 (SPEC section 7);
 * until then it only includes
 * the engine's declarations, so that cmake/plugins.cmake can list every engine
 * file from work package 1 on (CMake stops on a listed file that does not
 * exist).
 */

#include "slPrivate.h"
