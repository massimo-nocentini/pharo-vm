/* slClock.c -- the clock of the SQLitePlugin's engine: monotonic
 * microseconds, clock_gettime(CLOCK_MONOTONIC) on POSIX and Emscripten,
 * QueryPerformanceCounter on _WIN32.  The deadline of SPEC 3.8 and the
 * elapsed times of the headers read it; test builds can shift it
 * (sl_test_clock_offset).
 */

/* before any include: clock_gettime under -std=c99 (the C tests compile
   the engine so; the CMake build compiles it with the glue under
   -std=gnu99, where this is harmless) */
#define _POSIX_C_SOURCE 200809L

#include "slPrivate.h"

#ifdef _WIN32
# include <windows.h>
#else
# include <time.h>
#endif

#ifdef SL_TESTING
static int64_t offsetUs;

SL_API void
sl_test_clock_offset(int64_t us)
{
	offsetUs = us;
}
#endif

SL_API int64_t
sl_clock_us(void)
{
	int64_t us;
#ifdef _WIN32
	static LARGE_INTEGER frequency;
	LARGE_INTEGER now;

	if (frequency.QuadPart == 0) {
		QueryPerformanceFrequency(&frequency);
	}
	QueryPerformanceCounter(&now);
	us = (int64_t)(now.QuadPart / frequency.QuadPart) * 1000000
	     + (int64_t)(now.QuadPart % frequency.QuadPart) * 1000000 / (int64_t)frequency.QuadPart;
#else
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	us = (int64_t)t.tv_sec * 1000000 + (int64_t)(t.tv_nsec / 1000);
#endif
#ifdef SL_TESTING
	us += offsetUs;
#endif
	return us;
}
