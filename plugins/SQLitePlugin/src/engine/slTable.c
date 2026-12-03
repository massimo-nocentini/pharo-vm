/* slTable.c -- the handle table of the SQLitePlugin's engine (SPEC 3.3).
 *
 * A handle is (1 << 56) | kind << 57 | nonce << 40 | generation << 20 |
 * index: a SmallInteger >= 2^56 and < 2^60.  The table holds only C memory
 * (never an oop): 64 slots at first, doubled on demand (sqlite3_realloc64,
 * so the hard heap limit counts it) up to 2^20.  Free slots are reused
 * first in, first out; a freed slot's generation is incremented (2^20 - 1
 * wraps to 1), and a slot used for the first time gets a random generation,
 * so a released handle answers "not found" and a forged one is found only
 * by chance.  The nonce (16 bits, never 0) is drawn at every init and every
 * release-all, different from the previous one: every older handle is stale
 * then.
 *
 * Parents and children: a child slot has parent A (its connection; a
 * backup's destination) and, for a backup, parent B (its source); it is on
 * parent A's child list through nextA/prevA and on parent B's through
 * nextB/prevB, so a connection finds every object to close before
 * sqlite3_close (SPEC 3.5).  Rule: nothing outside the table holds a pointer
 * into it (the table moves when it grows); links are indices + 1.
 *
 * The live children of every connection are counted in its sl_conn block
 * (by kind), and a backup also counts on its destination's
 * backupDestinations (SPEC 3.7, CS-M1): sl_slot_new and sl_slot_free keep
 * both.
 */

#include <string.h>

#include "slPrivate.h"

#define SL_GEN_MASK ((UINT32_C(1) << 20) - 1)
#define SL_HANDLE_MARK (INT64_C(1) << 56)

SL_API sl_slot *sl_slots;
SL_API uint32_t sl_slot_count;

static uint32_t freeHead, freeTail;     /* index + 1 */
static uint32_t maxSlots = (uint32_t)SL_MAX_HANDLES;
static uint32_t nonce, previousNonce;
static uint64_t rng;

/* splitmix64 */
SL_API uint64_t
sl_random(void)
{
	uint64_t z = (rng += UINT64_C(0x9E3779B97F4A7C15));

	z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
	return z ^ (z >> 31);
}

SL_API void
sl_table_new_nonce(void)
{
	uint32_t n;

	do {
		n = (uint32_t)(sl_random() & 0xFFFF);
	} while (n == 0 || n == previousNonce || n == nonce);
	previousNonce = nonce;
	nonce = n;
}

SL_API uint32_t
sl_table_nonce(void)
{
	return nonce;
}

SL_API void
sl_table_init(uint64_t seed)
{
	rng ^= seed;
	sl_table_new_nonce();
}

SL_API void
sl_table_free(void)
{
	sqlite3_free(sl_slots);
	sl_slots = NULL;
	sl_slot_count = 0;
	freeHead = freeTail = 0;
}

static int
grow(void)
{
	uint32_t n = sl_slot_count == 0 ? 64 : sl_slot_count * 2, i;
	sl_slot *s;

	if (n > maxSlots) {
		n = maxSlots;
	}
	if (n <= sl_slot_count) {
		return SL_TABLE_FULL;
	}
	s = sqlite3_realloc64(sl_slots, (sqlite3_uint64)n * sizeof *s);
	if (s == NULL) {
		return SQLITE_NOMEM;
	}
	memset(s + sl_slot_count, 0, (size_t)(n - sl_slot_count) * sizeof *s);
	for (i = sl_slot_count; i < n; i++) {
		if (freeTail != 0) {
			s[freeTail - 1].nextFree = i + 1;
		} else {
			freeHead = i + 1;
		}
		freeTail = i + 1;
	}
	sl_slots = s;
	sl_slot_count = n;
	return 0;
}

SL_API int
sl_table_reserve(void)
{
	return freeHead != 0 ? 0 : grow();
}

static int64_t
handleOf(uint32_t index)
{
	const sl_slot *s = &sl_slots[index];

	return SL_HANDLE_MARK | (int64_t)s->kind << 57 | (int64_t)nonce << 40 | (int64_t)s->generation << 20
	       | (int64_t)index;
}

static sl_conn *
connOf(uint32_t parent)
{
	return parent != 0 && sl_slots[parent - 1].kind == SL_KIND_CONNECTION ? sl_slots[parent - 1].obj : NULL;
}

/* links child (index + 1) at the head of parent's list through its A or B links */
static void
linkChild(uint32_t parent, uint32_t child, int viaB)
{
	sl_slot *p = &sl_slots[parent - 1], *c = &sl_slots[child - 1];
	uint32_t head = p->firstChild;

	if (viaB) {
		c->nextB = head;
		c->prevB = 0;
	} else {
		c->nextA = head;
		c->prevA = 0;
	}
	if (head != 0) {
		sl_slot *h = &sl_slots[head - 1];

		if (h->parentA == parent) {
			h->prevA = child;
		} else {
			h->prevB = child;
		}
	}
	p->firstChild = child;
}

static void
unlinkChild(uint32_t parent, uint32_t child, int viaB)
{
	sl_slot *p = &sl_slots[parent - 1], *c = &sl_slots[child - 1];
	uint32_t next = viaB ? c->nextB : c->nextA, prev = viaB ? c->prevB : c->prevA;

	if (prev != 0) {
		sl_slot *q = &sl_slots[prev - 1];

		if (q->parentA == parent) {
			q->nextA = next;
		} else {
			q->nextB = next;
		}
	} else {
		p->firstChild = next;
	}
	if (next != 0) {
		sl_slot *q = &sl_slots[next - 1];

		if (q->parentA == parent) {
			q->prevA = prev;
		} else {
			q->prevB = prev;
		}
	}
}

SL_API int64_t
sl_slot_new(int kind, void *obj, uint32_t parentA, uint32_t parentB)
{
	uint32_t index = freeHead - 1;
	sl_slot *s = &sl_slots[index];
	sl_conn *a = connOf(parentA), *b = connOf(parentB);

	freeHead = s->nextFree;
	if (freeHead == 0) {
		freeTail = 0;
	}
	if (s->generation == 0) {       /* first use: a random generation */
		s->generation = (uint32_t)(sl_random() & SL_GEN_MASK);
		if (s->generation == 0) {
			s->generation = 1;
		}
	}
	s->obj = obj;
	s->kind = (uint8_t)kind;
	s->live = 1;
	s->parentA = parentA;
	s->parentB = parentB;
	s->firstChild = 0;
	s->nextA = s->prevA = s->nextB = s->prevB = 0;
	s->nextFree = 0;
	s->ncols = 0;
	s->execution = 1;
	s->reprepares = 0;
	s->pending = 0;
	s->columnsHash = 0;
	s->rowsThisExecution = 0;
	s->carriedUs = 0;
	s->finished = 0;
	if (parentA != 0) {
		linkChild(parentA, index + 1, 0);
	}
	if (parentB != 0) {
		linkChild(parentB, index + 1, 1);
	}
	if (a != NULL) {
		a->live[kind]++;
		if (kind == SL_KIND_BACKUP) {
			a->backupDestinations++;
		}
	}
	if (b != NULL) {
		b->live[kind]++;
	}
	if (kind == SL_KIND_CONNECTION) {
		((sl_conn *)obj)->index = index;
	}
	return handleOf(index);
}

SL_API void
sl_slot_free(uint32_t index)
{
	sl_slot *s = &sl_slots[index];
	sl_conn *a = connOf(s->parentA), *b = connOf(s->parentB);

	if (!s->live) {
		return;
	}
	if (s->parentA != 0) {
		unlinkChild(s->parentA, index + 1, 0);
	}
	if (s->parentB != 0) {
		unlinkChild(s->parentB, index + 1, 1);
	}
	if (a != NULL) {
		a->live[s->kind]--;
		if (s->kind == SL_KIND_BACKUP && !s->finished) {
			a->backupDestinations--;
		}
	}
	if (b != NULL) {
		b->live[s->kind]--;
	}
	s->live = 0;
	s->obj = NULL;
	s->parentA = s->parentB = 0;
	s->generation = s->generation >= SL_GEN_MASK ? 1 : s->generation + 1;
	s->nextFree = 0;
	if (freeTail != 0) {
		sl_slots[freeTail - 1].nextFree = index + 1;
	} else {
		freeHead = index + 1;
	}
	freeTail = index + 1;
}

/* the slot index of a live handle of any kind, or SL_E_KIND (not a handle) / SL_E_NOTFOUND */
SL_API int64_t
sl_slot_find_any(int64_t h)
{
	uint32_t index, generation, kind, n;

	if (h < SL_HANDLE_MARK || h >= (INT64_C(1) << 60) || (kind = (uint32_t)(h >> 57) & 7) >= SL_KINDS) {
		return SL_E_KIND;
	}
	n = (uint32_t)(h >> 40) & 0xFFFF;
	generation = (uint32_t)(h >> 20) & SL_GEN_MASK;
	index = (uint32_t)h & SL_GEN_MASK;
	if (n != nonce || index >= sl_slot_count || !sl_slots[index].live || sl_slots[index].generation != generation
	    || sl_slots[index].kind != kind) {
		sl_stat[SL_STAT_STALE]++;
		return SL_E_NOTFOUND;
	}
	return index;
}

SL_API int64_t
sl_slot_find(int64_t h, int kind)
{
	if (h < SL_HANDLE_MARK || h >= (INT64_C(1) << 60) || (int)((h >> 57) & 7) != kind) {
		return SL_E_KIND;
	}
	return sl_slot_find_any(h);
}

SL_API uint32_t
sl_child_first(uint32_t index)
{
	return sl_slots[index].firstChild;
}

SL_API uint32_t
sl_child_next(uint32_t index, uint32_t child)
{
	const sl_slot *c = &sl_slots[child - 1];

	return c->parentA == index + 1 ? c->nextA : c->nextB;
}

#ifdef SL_TESTING
SL_API void
sl_test_set_max_handles(uint32_t n)
{
	maxSlots = n == 0 || n > (uint32_t)SL_MAX_HANDLES ? (uint32_t)SL_MAX_HANDLES : n;
}

SL_API uint32_t
sl_test_table_size(void)
{
	return sl_slot_count;
}

SL_API uint32_t
sl_test_nonce(void)
{
	return nonce;
}
#endif
