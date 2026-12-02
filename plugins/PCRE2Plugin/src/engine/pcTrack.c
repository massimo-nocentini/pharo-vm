/* pcTrack.c -- the tracking allocator of the PCRE2Plugin (SPEC 3.7): the
 * only malloc and free PCRE2 sees, through one general context per width
 * (pcre2_general_context_create_*(pc_track_malloc, pc_track_free, NULL)),
 * and the allocator of the engine's own scratch buffers (converted
 * patterns, widened subjects).
 *
 * Every block carries a 16-byte header holding its size, so that free
 * knows what to subtract.  The engine sets a cap before every call
 * (pc_track_begin): an allocation that would pass it answers NULL and sets
 * pc_tracker.refused, and PCRE2 turns the NULL into its own error (compile
 * error 121, match error -48).  There is no setjmp anywhere: PCRE2 never
 * aborts (no PCRE2_DEBUG, no SLJIT_DEBUG).
 *
 * Not seen here: sljit's executable memory and the JIT stacks' bodies
 * (accounted by PCRE2_INFO_JITSIZE and the JIT stack maximum).
 */

#include <stdlib.h>
#include <string.h>

#include "pcPrivate.h"

#define PC_TRACK_HEADER ((size_t)16)

PC_API pc_tracker_t pc_tracker = { 0, 0, SIZE_MAX, 0, 0 };

PC_API void *
pc_track_malloc(size_t size, void *data)
{
	unsigned char *block;
	size_t total;

	(void)data;
	if (size > SIZE_MAX - PC_TRACK_HEADER) {
		pc_tracker.refused = 1;
		return NULL;
	}
	total = size + PC_TRACK_HEADER;
	if (pc_tracker.live > pc_tracker.cap || total > pc_tracker.cap - pc_tracker.live) {
		pc_tracker.refused = 1;
		return NULL;
	}
	if (pc_tracker.refuseIn != 0 && --pc_tracker.refuseIn == 0) {
		pc_tracker.refused = 1;
		return NULL;
	}
	if ((block = malloc(total)) == NULL) {
		pc_tracker.refused = 1;
		return NULL;
	}
	memcpy(block, &total, sizeof total);
	pc_tracker.live += total;
	if (pc_tracker.live > pc_tracker.peak) {
		pc_tracker.peak = pc_tracker.live;
	}
	return block + PC_TRACK_HEADER;
}

PC_API void
pc_track_free(void *p, void *data)
{
	unsigned char *block;
	size_t total;

	(void)data;
	if (p == NULL) {
		return;
	}
	block = (unsigned char *)p - PC_TRACK_HEADER;
	memcpy(&total, block, sizeof total);
	pc_tracker.live -= total;
	free(block);
}

PC_API void
pc_track_begin(uint64_t room)
{
	pc_tracker.cap = room >= (uint64_t)(SIZE_MAX - pc_tracker.live) ? SIZE_MAX : pc_tracker.live + (size_t)room;
	pc_tracker.peak = pc_tracker.live;
	pc_tracker.refused = 0;
}

PC_API void
pc_track_end(void)
{
	pc_tracker.cap = SIZE_MAX;
}
