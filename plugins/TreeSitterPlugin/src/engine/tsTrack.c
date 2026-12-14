/* tsTrack.c -- intrusive tracking allocator + epoch OOM guard for tree-sitter.
 *
 * tree-sitter's default allocator calls abort() on malloc/calloc/realloc
 * failure and assumes non-NULL return values for size > 0.  This allocator
 * wraps malloc/calloc/realloc/free via ts_set_allocator() with a 32-byte
 * aligned intrusive header so we have:
 *   1. Exact live/peak byte accounting for cooperative cancellation inside
 *      TSParseOptions.progress_callback and TSQueryCursorOptions.progress_callback.
 *   2. An epoch-scoped emergency longjmp guard for fresh one-shot calls
 *      (parse_oneshot, query_compile) so exceeding hard_cap or real OOM
 *      unwinds cleanly and frees every block in that epoch without aborting
 *      the VM or leaking memory.
 */

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "tsInternal.h"

#define TS_ALLOC_MAGIC 0x5453414C4C4F4331ULL /* "TSALLOC1" */

/* 32-byte (or 48-byte on 64-bit) aligned header; size is a multiple of 16
 * so the returned payload pointer preserves max_align_t alignment. */
typedef struct ts_alloc_hdr {
	struct ts_alloc_hdr *prev;
	struct ts_alloc_hdr *next;
	size_t size;
	uint64_t epoch;
	uint64_t magic;
	uint64_t pad;
} ts_alloc_hdr;

_Static_assert((sizeof(ts_alloc_hdr) % 16u) == 0u, "ts_alloc_hdr must be 16-byte aligned");

static ts_alloc_hdr *g_head = NULL;
static uint64_t g_live_bytes = 0;
static uint64_t g_peak_bytes = 0;
static uint64_t g_alloc_count = 0;
static uint64_t g_free_count = 0;
static uint64_t g_oom_trips = 0;
static uint64_t g_mem_budget = TS_DEFAULT_MEM_BUDGET_BYTES;

static uint64_t g_next_epoch = 1;
static uint64_t g_cur_epoch = 0;      /* 0 = persistent / unguarded */
static jmp_buf *g_oom_jmp = NULL;
static uint64_t g_hard_cap = 0;
static int g_installed = 0;

static void
hdr_link(ts_alloc_hdr *h)
{
	h->prev = NULL;
	h->next = g_head;
	if (g_head != NULL) {
		g_head->prev = h;
	}
	g_head = h;
}

static void
hdr_unlink(ts_alloc_hdr *h)
{
	if (h->prev != NULL) {
		h->prev->next = h->next;
	} else {
		g_head = h->next;
	}
	if (h->next != NULL) {
		h->next->prev = h->prev;
	}
	h->prev = NULL;
	h->next = NULL;
}

static void
oom_trip(void)
{
	g_oom_trips++;
	if (g_oom_jmp != NULL) {
		jmp_buf *env = g_oom_jmp;
		g_oom_jmp = NULL;
		longjmp(*env, 1);
	}
	/* Should only be reached if real OS malloc fails outside an epoch guard. */
	abort();
}

static int
would_exceed_hard_cap(size_t add_bytes)
{
	if (g_oom_jmp == NULL || g_hard_cap == 0) {
		return 0;
	}
	if (add_bytes > g_hard_cap) {
		return 1;
	}
	return g_live_bytes > (g_hard_cap - add_bytes);
}

static void *
ts_track_malloc(size_t size)
{
	size_t req = (size == 0) ? 1u : size;
	size_t gross;
	ts_alloc_hdr *h;

	if (req > SIZE_MAX - sizeof(ts_alloc_hdr)) {
		oom_trip();
	}
	gross = sizeof(ts_alloc_hdr) + req;
	if (would_exceed_hard_cap(gross)) {
		oom_trip();
	}
	h = (ts_alloc_hdr *)malloc(gross);
	if (h == NULL) {
		oom_trip();
	}
	h->size = req;
	h->epoch = g_cur_epoch;
	h->magic = TS_ALLOC_MAGIC;
	h->pad = 0;
	hdr_link(h);
	g_live_bytes += gross;
	if (g_live_bytes > g_peak_bytes) {
		g_peak_bytes = g_live_bytes;
	}
	g_alloc_count++;
	return (void *)(h + 1);
}

static void *
ts_track_calloc(size_t count, size_t size)
{
	size_t total;
	size_t gross;
	ts_alloc_hdr *h;

	if (count == 0 || size == 0) {
		total = 1u;
	} else {
		if (count > (SIZE_MAX - sizeof(ts_alloc_hdr)) / size) {
			oom_trip();
		}
		total = count * size;
	}
	gross = sizeof(ts_alloc_hdr) + total;
	if (would_exceed_hard_cap(gross)) {
		oom_trip();
	}
	h = (ts_alloc_hdr *)calloc(1u, gross);
	if (h == NULL) {
		oom_trip();
	}
	h->size = total;
	h->epoch = g_cur_epoch;
	h->magic = TS_ALLOC_MAGIC;
	h->pad = 0;
	hdr_link(h);
	g_live_bytes += gross;
	if (g_live_bytes > g_peak_bytes) {
		g_peak_bytes = g_live_bytes;
	}
	g_alloc_count++;
	return (void *)(h + 1);
}

static void
ts_track_free(void *ptr)
{
	ts_alloc_hdr *h;
	size_t gross;

	if (ptr == NULL) {
		return;
	}
	h = ((ts_alloc_hdr *)ptr) - 1;
	assert(h->magic == TS_ALLOC_MAGIC);
	gross = sizeof(ts_alloc_hdr) + h->size;
	hdr_unlink(h);
	if (g_live_bytes >= gross) {
		g_live_bytes -= gross;
	} else {
		g_live_bytes = 0;
	}
	g_free_count++;
	h->magic = 0;
	free(h);
}

static void *
ts_track_realloc(void *ptr, size_t size)
{
	ts_alloc_hdr *old_h;
	ts_alloc_hdr *new_h;
	size_t old_size;
	size_t req;
	size_t delta;

	if (ptr == NULL) {
		return ts_track_malloc(size);
	}
	if (size == 0) {
		ts_track_free(ptr);
		return NULL;
	}
	req = size;
	old_h = ((ts_alloc_hdr *)ptr) - 1;
	assert(old_h->magic == TS_ALLOC_MAGIC);
	old_size = old_h->size;
	if (req > SIZE_MAX - sizeof(ts_alloc_hdr)) {
		oom_trip();
	}
	delta = (req > old_size) ? (req - old_size) : 0u;
	if (delta > 0 && would_exceed_hard_cap(delta)) {
		oom_trip();
	}
	/* Unlink before realloc so the linked list stays valid even if realloc
	 * moves the block or fails (if realloc fails, old_h is still intact,
	 * so we re-link it before tripping OOM). */
	hdr_unlink(old_h);
	new_h = (ts_alloc_hdr *)realloc(old_h, sizeof(ts_alloc_hdr) + req);
	if (new_h == NULL) {
		hdr_link(old_h);
		oom_trip();
	}
	new_h->size = req;
	/* Keep original epoch if it belonged to an older persistent allocation;
	 * only tag with current epoch if it already belonged to current epoch. */
	if (new_h->epoch == 0 && g_cur_epoch != 0) {
		/* Leave epoch == 0 so aborting g_cur_epoch won't free a persistent block */
	}
	hdr_link(new_h);
	if (req >= old_size) {
		g_live_bytes += (req - old_size);
	} else if (g_live_bytes >= (old_size - req)) {
		g_live_bytes -= (old_size - req);
	} else {
		g_live_bytes = 0;
	}
	if (g_live_bytes > g_peak_bytes) {
		g_peak_bytes = g_live_bytes;
	}
	g_alloc_count++;
	g_free_count++;
	return (void *)(new_h + 1);
}

TS_ENG_API void
ts_track_install(uint64_t mem_budget)
{
	g_mem_budget = mem_budget;
	if (!g_installed) {
		ts_set_allocator(ts_track_malloc, ts_track_calloc, ts_track_realloc, ts_track_free);
		g_installed = 1;
	}
}

TS_ENG_API void
ts_track_free_ptr(void *ptr)
{
	ts_track_free(ptr);
}

TS_ENG_API void
ts_track_set_budget(uint64_t mem_budget)
{
	g_mem_budget = mem_budget;
}

TS_ENG_API uint64_t
ts_track_get_budget(void)
{
	return g_mem_budget;
}

TS_ENG_API uint64_t
ts_track_live_bytes(void)
{
	return g_live_bytes;
}

TS_ENG_API uint64_t
ts_track_peak_bytes(void)
{
	return g_peak_bytes;
}

TS_ENG_API uint64_t
ts_track_alloc_count(void)
{
	return g_alloc_count;
}

TS_ENG_API uint64_t
ts_track_free_count(void)
{
	return g_free_count;
}

TS_ENG_API uint64_t
ts_track_oom_trips(void)
{
	return g_oom_trips;
}

TS_ENG_API void
ts_track_reset_counters(void)
{
	g_peak_bytes = g_live_bytes;
	g_oom_trips = 0;
}

TS_ENG_API uint64_t
ts_track_epoch_begin(jmp_buf *env, uint64_t hard_cap)
{
	uint64_t epoch = g_next_epoch++;
	if (epoch == 0) {
		epoch = g_next_epoch++;
	}
	g_cur_epoch = epoch;
	g_oom_jmp = env;
	g_hard_cap = hard_cap;
	return epoch;
}

TS_ENG_API void
ts_track_epoch_end(void)
{
	g_oom_jmp = NULL;
	g_hard_cap = 0;
	g_cur_epoch = 0;
}

TS_ENG_API void
ts_track_epoch_abort(uint64_t epoch)
{
	ts_alloc_hdr *cur = g_head;

	g_oom_jmp = NULL;
	g_hard_cap = 0;
	g_cur_epoch = 0;

	if (epoch == 0) {
		return;
	}
	while (cur != NULL) {
		ts_alloc_hdr *next = cur->next;
		if (cur->epoch == epoch) {
			size_t gross = sizeof(ts_alloc_hdr) + cur->size;
			hdr_unlink(cur);
			if (g_live_bytes >= gross) {
				g_live_bytes -= gross;
			} else {
				g_live_bytes = 0;
			}
			g_free_count++;
			cur->magic = 0;
			free(cur);
		}
		cur = next;
	}
}
