/* gvTable.c -- the handles of the GhosttyPlugin's engine, and the few
 * services its files share: the clock and the texts of errno.
 *
 * A handle is (1 << 56) | kind << 57 | nonce << 40 | generation << 20 |
 * index, as the SQLitePlugin's (slTable.c): a SmallInteger >= 2^56 and
 * < 2^60, never an address.  The table grows by doubling up to 2^20 slots;
 * free slots are reused first in, first out.  A freed slot's generation is
 * incremented, and a slot used for the first time gets a random one, so a
 * released handle answers "not found", and a forged one is found only by
 * chance.  The nonce (16 bits, never 0) is drawn at every load and at every
 * release-all: every older handle is stale then.
 */

/* the POSIX strerror_r, not GNU's */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gvEngine.h"

#define INDEX_BITS 20
#define INDEX_MASK ((UINT32_C(1) << INDEX_BITS) - 1)
#define HANDLE_MARK (INT64_C(1) << 56)

typedef struct {
	void *object;		/* NULL: the slot is free */
	uint32_t generation;	/* 0: never used */
	uint32_t nextFree;	/* index + 1 */
	int kind;
} Slot;

static Slot *slots;
static uint32_t slotCount;
static uint32_t freeHead, freeTail;	/* index + 1 */
static uint32_t live[GV_KINDS];
static uint32_t nonce;
static uint64_t rng;
static gvHost theHost;

/* splitmix64 */
static uint64_t
nextRandom(void)
{
	uint64_t z = (rng += UINT64_C(0x9E3779B97F4A7C15));

	z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
	return z ^ (z >> 31);
}

static void
newNonce(void)
{
	uint32_t n;

	do {
		n = (uint32_t)(nextRandom() & 0xFFFF);
	} while (n == 0 || n == nonce);
	nonce = n;
}

GV_API void
gvEngineInit(const gvHost *host)
{
	theHost = *host;
	rng ^= host->seed;
	newNonce();
}

GV_API const gvHost *
gvTheHost(void)
{
	return &theHost;
}

GV_API int64_t
gvNow(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

GV_API const char *
gvErrorString(int code, char *buffer, size_t size)
{
	if (strerror_r(code, buffer, size) != 0) {
		snprintf(buffer, size, "Unknown error %d", code);
	}
	return buffer;
}

GV_API int
gvHandleReserve(void)
{
	uint32_t n = slotCount == 0 ? 64 : slotCount * 2, i;
	Slot *grown;

	if (freeHead != 0) {
		return 0;
	}
	if (n > INDEX_MASK + 1) {
		return GV_E_LIMIT;
	}
	if ((grown = realloc(slots, n * sizeof *grown)) == NULL) {
		return GV_E_NOMEM;
	}
	memset(grown + slotCount, 0, (n - slotCount) * sizeof *grown);
	for (i = slotCount; i < n - 1; i++) {
		grown[i].nextFree = i + 2;
	}
	freeHead = slotCount + 1;
	freeTail = n;
	slots = grown;
	slotCount = n;
	return 0;
}

GV_API int64_t
gvHandleNew(int kind, void *object)
{
	uint32_t index = freeHead - 1;
	Slot *s = &slots[index];

	freeHead = s->nextFree;
	if (freeHead == 0) {
		freeTail = 0;
	}
	while (s->generation == 0) {
		s->generation = (uint32_t)(nextRandom() & INDEX_MASK);
	}
	s->object = object;
	s->kind = kind;
	s->nextFree = 0;
	live[kind]++;
	return HANDLE_MARK | (int64_t)kind << 57 | (int64_t)nonce << 40 | (int64_t)s->generation << INDEX_BITS | index;
}

/* kind 0: any */
static int
findSlot(int64_t handle, int kind, uint32_t *index)
{
	int k = (int)((handle >> 57) & 7);
	uint32_t i = (uint32_t)handle & INDEX_MASK;

	if (handle < HANDLE_MARK || handle >= (INT64_C(1) << 60) || k == 0 || k >= GV_KINDS || (kind != 0 && k != kind)
	    || (handle & HANDLE_MARK) == 0) {
		return GV_E_KIND;
	}
	if (((uint32_t)(handle >> 40) & 0xFFFF) != nonce || i >= slotCount || slots[i].object == NULL || slots[i].kind != k
	    || slots[i].generation != ((uint32_t)(handle >> INDEX_BITS) & INDEX_MASK)) {
		return GV_E_NOTFOUND;
	}
	*index = i;
	return 0;
}

GV_API int
gvFind(int64_t handle, int kind, void **object)
{
	uint32_t index;
	int code = findSlot(handle, kind, &index);

	if (code == 0) {
		*object = slots[index].object;
	}
	return code;
}

GV_API uint32_t
gvLive(int kind)
{
	return live[kind];
}

static void
releaseSlot(uint32_t index)
{
	Slot *s = &slots[index];
	void *object = s->object;

	/* the handle first: nothing finds the object while it is freed */
	s->object = NULL;
	s->generation = s->generation >= INDEX_MASK ? 1 : s->generation + 1;
	s->nextFree = 0;
	if (freeTail != 0) {
		slots[freeTail - 1].nextFree = index + 1;
	} else {
		freeHead = index + 1;
	}
	freeTail = index + 1;
	live[s->kind]--;
	if (s->kind == GV_KIND_TERMINAL) {
		gvTermFree(object);
	} else if (s->kind == GV_KIND_PTY) {
		gvPtyFree(object);
	} else {
		gvPainterFree(object);
	}
}

GV_API int
gvRelease(int64_t handle)
{
	uint32_t index;
	int code = findSlot(handle, 0, &index);

	if (code == 0) {
		releaseSlot(index);
	}
	return code;
}

GV_API uint32_t
gvReleaseAll(void)
{
	uint32_t i, n = 0;

	gvPtyMuteAll();
	for (i = 0; i < slotCount; i++) {
		if (slots[i].object != NULL) {
			releaseSlot(i);
			n++;
		}
	}
	free(slots);
	slots = NULL;
	slotCount = freeHead = freeTail = 0;
	newNonce();
	return n;
}
