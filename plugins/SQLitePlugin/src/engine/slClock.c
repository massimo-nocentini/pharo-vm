/* slClock.c -- the clock of the SQLitePlugin's engine: monotonic
 * microseconds, clock_gettime(CLOCK_MONOTONIC) on POSIX and Emscripten,
 * QueryPerformanceCounter on _WIN32.
 * Filled by work package 2 (SPEC section 7); until then it only includes
 * the engine's declarations, so that cmake/plugins.cmake can list every engine
 * file from work package 1 on (CMake stops on a listed file that does not
 * exist).
 */

/* before any include: clock_gettime under -std=c99 */
#define _POSIX_C_SOURCE 200809L

#include "slPrivate.h"
