/* tsClock.c -- portable monotonic microsecond clock for TreeSitterPlugin. */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
# define _POSIX_C_SOURCE 200112L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
# define _DARWIN_C_SOURCE
#endif

#include "tsInternal.h"

#if defined(_WIN32)
# define WIN32_LEAN_AND_MEAN
# include <windows.h>

TS_ENG_API uint64_t
ts_clock_now_us(void)
{
	static LARGE_INTEGER freq;
	LARGE_INTEGER now;

	if (freq.QuadPart == 0) {
		QueryPerformanceFrequency(&freq);
	}
	if (freq.QuadPart == 0) {
		return 0;
	}
	QueryPerformanceCounter(&now);
	return (uint64_t)((now.QuadPart / freq.QuadPart) * 1000000ULL
	    + ((now.QuadPart % freq.QuadPart) * 1000000ULL) / (uint64_t)freq.QuadPart);
}
#else
# include <time.h>

TS_ENG_API uint64_t
ts_clock_now_us(void)
{
# if defined(CLOCK_MONOTONIC)
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
		return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
	}
# endif
	return 0;
}
#endif
