/* pcTable.c -- the handle table of the PCRE2Plugin (SPEC 3.3).
 *
 * The image never sees a C pointer: a compiled code is named by a handle,
 * a positive SmallInteger
 *
 *     (1 << 56) | (nonce << 40) | (generation << 20) | index
 *
 * with a 20-bit slot index, the slot's 20-bit generation and a 16-bit nonce
 * drawn once per load (and again by pc_free_all).  Every handle is >= 2^56
 * and < 2^57, so it is never mistaken for a status, and a handle from
 * another load, another session or before a free-all fails the nonce test.
 *
 * The table starts with 64 slots and doubles on demand up to 2^20.  Freed
 * slots go to the tail of a FIFO free list (a freed slot is reused last),
 * and a freed slot's generation is incremented (2^20 - 1 wraps to 1): a
 * stale handle can name a live code again only after 2^20 reuses of its
 * slot while it is kept, and even then the worst is a wrong free of a live
 * code, which its owner sees as "not found" and recompiles.
 *
 * The table holds only C memory, never an oop.  Its own array comes from
 * plain realloc (not the tracker: it is bookkeeping, not PCRE2's memory).
 */

#include <stdlib.h>
#include <string.h>

#include "pcPrivate.h"

#define PC_TABLE_FIRST 64u
#define PC_NO_SLOT UINT32_MAX

static pc_slot *slots;
static uint32_t size;		/* slots allocated */
static uint32_t live;
static uint32_t freeHead = PC_NO_SLOT, freeTail = PC_NO_SLOT;
static uint32_t nonce;		/* 1 .. 0xFFFF */
static uint32_t previousNonce;	/* kept across pc_table_release: the next load differs */
static uint64_t nonceState;

/* splitmix64 */
static uint64_t
mix(uint64_t *state)
{
	uint64_t z = (*state += UINT64_C(0x9E3779B97F4A7C15));

	z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
	return z ^ (z >> 31);
}

PC_API void
pc_table_new_nonce(uint64_t seed)
{
	uint32_t next;

	nonceState ^= seed;
	do {
		next = (uint32_t)(mix(&nonceState) & 0xFFFFu);
	} while (next == 0 || next == nonce || next == previousNonce);
	if (nonce != 0) {
		previousNonce = nonce;
	}
	nonce = next;
}

static void
pushFree(uint32_t index)
{
	slots[index].nextFree = PC_NO_SLOT;
	if (freeTail == PC_NO_SLOT) {
		freeHead = index;
	} else {
		slots[freeTail].nextFree = index;
	}
	freeTail = index;
}

static int
grow(void)
{
	uint32_t newSize, i;
	pc_slot *grown;

	if (size >= PC_MAX_HANDLES) {
		return PC_TABLE_FULL;
	}
	newSize = size == 0 ? PC_TABLE_FIRST : size * 2u;
	if (newSize > PC_MAX_HANDLES) {
		newSize = (uint32_t)PC_MAX_HANDLES;
	}
	if ((grown = realloc(slots, (size_t)newSize * sizeof *grown)) == NULL) {
		return -1;
	}
	slots = grown;
	memset(slots + size, 0, (size_t)(newSize - size) * sizeof *slots);
	for (i = size; i < newSize; i++) {
		slots[i].generation = 1;
		pushFree(i);
	}
	size = newSize;
	return 0;
}

PC_API int
pc_table_add(const pc_slot *proto, int64_t *handle)
{
	uint32_t index;
	int status;

	if (freeHead == PC_NO_SLOT && (status = grow()) != 0) {
		return status;
	}
	index = freeHead;
	freeHead = slots[index].nextFree;
	if (freeHead == PC_NO_SLOT) {
		freeTail = PC_NO_SLOT;
	}
	{
		uint32_t generation = slots[index].generation;

		slots[index] = *proto;
		slots[index].generation = generation;
		slots[index].live = 1;
		slots[index].nextFree = PC_NO_SLOT;
	}
	live++;
	*handle = (int64_t)(PC_HANDLE_TAG | ((uint64_t)nonce << 40)
	                    | ((uint64_t)slots[index].generation << PC_FIELD_BITS) | index);
	return 0;
}

PC_API pc_slot *
pc_table_get(int64_t handle)
{
	uint64_t h = (uint64_t)handle;
	uint32_t index, generation;

	if (handle < 0 || (h >> 56) != 1 || ((h >> 40) & 0xFFFFu) != nonce || nonce == 0) {
		return NULL;
	}
	index = (uint32_t)(h & PC_FIELD_MASK);
	generation = (uint32_t)((h >> PC_FIELD_BITS) & PC_FIELD_MASK);
	if (index >= size || !slots[index].live || slots[index].generation != generation) {
		return NULL;
	}
	return &slots[index];
}

static void
release(uint32_t index, pc_slot *removed)
{
	*removed = slots[index];
	slots[index].code = NULL;
	slots[index].live = 0;
	slots[index].generation = slots[index].generation >= PC_FIELD_MASK ? 1 : slots[index].generation + 1;
	pushFree(index);
	live--;
}

PC_API int
pc_table_remove(int64_t handle, pc_slot *removed)
{
	pc_slot *slot = pc_table_get(handle);

	if (slot == NULL) {
		return 0;
	}
	release((uint32_t)(slot - slots), removed);
	return 1;
}

PC_API int
pc_table_remove_next(uint32_t *cursor, pc_slot *removed)
{
	uint32_t i;

	for (i = *cursor; i < size; i++) {
		if (slots[i].live) {
			release(i, removed);
			*cursor = i + 1;
			return 1;
		}
	}
	*cursor = size;
	return 0;
}

PC_API uint32_t
pc_table_live(void)
{
	return live;
}

PC_API void
pc_table_release(void)
{
	free(slots);
	slots = NULL;
	size = live = 0;
	freeHead = freeTail = PC_NO_SLOT;
	if (nonce != 0) {
		previousNonce = nonce;
	}
	nonce = 0;
}
