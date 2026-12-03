/* slFunc.c -- the C authorizer of the SQLitePlugin's engine (SPEC 3.15;
 * section 10 keeps SQLite's built-in LIKE and GLOB).  Filled by work
 * packages 2 and 4 (SPEC section 7); until then it only includes
 * the engine's declarations, so that cmake/plugins.cmake can list every engine
 * file from work package 1 on (CMake stops on a listed file that does not
 * exist).
 */

#include "slPrivate.h"
