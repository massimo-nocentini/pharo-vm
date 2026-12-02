/* pcClock.c -- the monotonic clock of the PCRE2Plugin's time slices, in
 * microseconds: clock_gettime(CLOCK_MONOTONIC) on POSIX systems and
 * Emscripten, QueryPerformanceCounter on Windows.  _POSIX_C_SOURCE comes
 * before any include: the plugin compiles with -std=c99, under which
 * <time.h> declares neither clock_gettime nor CLOCK_MONOTONIC otherwise.
 */

#define _POSIX_C_SOURCE 200809L

#include "pcPrivate.h"

#ifdef _WIN32
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# include <windows.h>

PC_API uint64_t
pc_now_us(void)
{
	static LARGE_INTEGER frequency;
	LARGE_INTEGER now;

	if (frequency.QuadPart == 0) {
		QueryPerformanceFrequency(&frequency);
	}
	QueryPerformanceCounter(&now);
	/* split to avoid overflowing for counters of many days */
	return (uint64_t)(now.QuadPart / frequency.QuadPart) * UINT64_C(1000000)
	     + (uint64_t)(now.QuadPart % frequency.QuadPart) * UINT64_C(1000000) / (uint64_t)frequency.QuadPart;
}

#else
# include <time.h>

PC_API uint64_t
pc_now_us(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
		return 0;
	}
	return (uint64_t)now.tv_sec * UINT64_C(1000000) + (uint64_t)now.tv_nsec / UINT64_C(1000);
}
#endif
