/* limit.h -- the time limits of the tests.
 *
 * On a busy machine a call takes longer now and then, although it does no more:
 * the caches are cold, the clock is low.  So what misses its limit runs again,
 * three times in all, and fails when every run missed it.  Work that is really
 * too much does.  Each miss is printed.
 *
 *	int misses = 0;
 *
 *	do {
 *		ms = flood();
 *	} while (limited && againAfter(ms, 25, "yes", &misses));
 *	CHECKF(misses < LIMIT_RUNS, "yes: ...");
 */

#ifndef LIMIT_H
#define LIMIT_H

#include <stdio.h>

#define LIMIT_RUNS 3

static int
againAfter(double ms, double limit, const char *name, int *misses)
{
	if (ms <= limit) {
		return 0;
	}
	++*misses;
	printf("missed: %s took %.1f ms, the limit is %.0f (run %d of %d)\n", name, ms, limit, *misses, LIMIT_RUNS);
	return *misses < LIMIT_RUNS;
}

#endif
