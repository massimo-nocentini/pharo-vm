/* tsTable.c -- session-nonced handle tables for parsers, trees, and queries.
 *
 * Handle layout (61-bit positive SmallInteger >= 2^56, fits cleanly on 64-bit Spur):
 *   bit 56     : 1 (guarantees handle >= 2^56)
 *   bits 54..55: kind (1=parser, 2=tree, 3=query)
 *   bits 44..53: 10-bit slot index (0..1023)
 *   bits 0..43 : 44-bit per-slot generation nonce derived from session seed
 *
 * Any forged, stale, cross-kind, freed, or cross-session handle fails with
 * TS_E_NOT_FOUND without ever dereferencing C pointers.
 */

#include <string.h>

#include "tsInternal.h"

#define TS_HANDLE_TAG_BIT  (1ULL << 56)
#define TS_HANDLE_KIND_SH  54u
#define TS_HANDLE_SLOT_SH  44u
#define TS_HANDLE_SLOT_MSK 0x3FFULL
#define TS_HANDLE_GEN_MSK  0xFFFFFFFFFFFULL

typedef struct ts_parser_slot {
	uint64_t handle;
	ts_parser_entry entry;
	int used;
} ts_parser_slot;

typedef struct ts_tree_slot {
	uint64_t handle;
	ts_tree_entry entry;
	int used;
} ts_tree_slot;

typedef struct ts_query_slot {
	uint64_t handle;
	ts_query_entry entry;
	int used;
} ts_query_slot;

static ts_parser_slot g_parsers[TS_MAX_PARSERS];
static ts_tree_slot   g_trees[TS_MAX_TREES];
static ts_query_slot  g_queries[TS_MAX_QUERIES];

static uint32_t g_live_parsers = 0;
static uint32_t g_live_trees = 0;
static uint32_t g_live_queries = 0;
static uint64_t g_rng_state = 0x5452454553495454ULL;

static uint64_t
next_nonce(void)
{
	uint64_t z = (g_rng_state += 0x9E3779B97F4A7C15ULL);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	z ^= (z >> 31);
	z &= TS_HANDLE_GEN_MSK;
	return (z == 0) ? 1ULL : z;
}

static uint64_t
make_handle(uint32_t kind, uint32_t slot)
{
	return TS_HANDLE_TAG_BIT
	     | ((uint64_t)(kind & 3u) << TS_HANDLE_KIND_SH)
	     | ((uint64_t)(slot & 0x3FFu) << TS_HANDLE_SLOT_SH)
	     | next_nonce();
}

static int
decode_handle(uint64_t handle, uint32_t expected_kind, uint32_t max_slots, uint32_t *out_slot)
{
	uint32_t kind;
	uint32_t slot;

	/* Top 7 bits must be exactly bit 56 (handles in [2^56, 2^57)) */
	if ((handle >> 56) != 1ULL) {
		return 0;
	}
	kind = (uint32_t)((handle >> TS_HANDLE_KIND_SH) & 3ULL);
	if (kind != expected_kind) {
		return 0;
	}
	slot = (uint32_t)((handle >> TS_HANDLE_SLOT_SH) & TS_HANDLE_SLOT_MSK);
	if (slot >= max_slots) {
		return 0;
	}
	*out_slot = slot;
	return 1;
}

TS_ENG_API void
ts_table_init(uint64_t session_seed)
{
	ts_table_free_all();
	memset(g_parsers, 0, sizeof(g_parsers));
	memset(g_trees, 0, sizeof(g_trees));
	memset(g_queries, 0, sizeof(g_queries));
	g_live_parsers = 0;
	g_live_trees = 0;
	g_live_queries = 0;
	g_rng_state = session_seed ^ 0xA5A55A5A12345678ULL;
	(void)next_nonce();
}

TS_ENG_API void
ts_table_free_all(void)
{
	uint32_t i;

	for (i = 0; i < TS_MAX_QUERIES; i++) {
		if (g_queries[i].used) {
			if (g_queries[i].entry.query != NULL) {
				ts_query_delete(g_queries[i].entry.query);
			}
			g_queries[i].used = 0;
			g_queries[i].handle = 0;
			g_queries[i].entry.query = NULL;
		}
	}
	for (i = 0; i < TS_MAX_TREES; i++) {
		if (g_trees[i].used) {
			if (g_trees[i].entry.tree != NULL) {
				ts_tree_delete(g_trees[i].entry.tree);
			}
			g_trees[i].used = 0;
			g_trees[i].handle = 0;
			g_trees[i].entry.tree = NULL;
		}
	}
	for (i = 0; i < TS_MAX_PARSERS; i++) {
		if (g_parsers[i].used) {
			if (g_parsers[i].entry.parser != NULL) {
				ts_parser_delete(g_parsers[i].entry.parser);
			}
			g_parsers[i].used = 0;
			g_parsers[i].handle = 0;
			g_parsers[i].entry.parser = NULL;
		}
	}
	g_live_parsers = 0;
	g_live_trees = 0;
	g_live_queries = 0;
}

TS_ENG_API void
ts_table_counts(uint32_t *parsers, uint32_t *trees, uint32_t *queries)
{
	if (parsers) *parsers = g_live_parsers;
	if (trees)   *trees   = g_live_trees;
	if (queries) *queries = g_live_queries;
}

TS_ENG_API int
ts_table_add_parser(TSParser *parser, uint32_t lang_id, uint64_t *out_handle)
{
	uint32_t i;
	for (i = 0; i < TS_MAX_PARSERS; i++) {
		if (!g_parsers[i].used) {
			g_parsers[i].used = 1;
			g_parsers[i].entry.parser = parser;
			g_parsers[i].entry.lang_id = lang_id;
			g_parsers[i].handle = make_handle(TS_HKIND_PARSER, i);
			g_live_parsers++;
			*out_handle = g_parsers[i].handle;
			return 0;
		}
	}
	return TS_E_LIMIT;
}

TS_ENG_API int
ts_table_get_parser(uint64_t handle, ts_parser_entry **out_entry)
{
	uint32_t slot;
	if (!decode_handle(handle, TS_HKIND_PARSER, TS_MAX_PARSERS, &slot)) {
		return TS_E_NOT_FOUND;
	}
	if (!g_parsers[slot].used || g_parsers[slot].handle != handle) {
		return TS_E_NOT_FOUND;
	}
	*out_entry = &g_parsers[slot].entry;
	return 0;
}

TS_ENG_API int
ts_table_free_parser(uint64_t handle)
{
	uint32_t slot;
	if (!decode_handle(handle, TS_HKIND_PARSER, TS_MAX_PARSERS, &slot)) {
		return TS_E_NOT_FOUND;
	}
	if (!g_parsers[slot].used || g_parsers[slot].handle != handle) {
		return TS_E_NOT_FOUND;
	}
	if (g_parsers[slot].entry.parser != NULL) {
		ts_parser_delete(g_parsers[slot].entry.parser);
	}
	g_parsers[slot].used = 0;
	g_parsers[slot].handle = 0;
	g_parsers[slot].entry.parser = NULL;
	if (g_live_parsers > 0) g_live_parsers--;
	return 0;
}

TS_ENG_API int
ts_table_add_tree(TSTree *tree, uint32_t lang_id, uint64_t *out_handle)
{
	uint32_t i;
	for (i = 0; i < TS_MAX_TREES; i++) {
		if (!g_trees[i].used) {
			g_trees[i].used = 1;
			g_trees[i].entry.tree = tree;
			g_trees[i].entry.lang_id = lang_id;
			g_trees[i].handle = make_handle(TS_HKIND_TREE, i);
			g_live_trees++;
			*out_handle = g_trees[i].handle;
			return 0;
		}
	}
	return TS_E_LIMIT;
}

TS_ENG_API int
ts_table_get_tree(uint64_t handle, ts_tree_entry **out_entry)
{
	uint32_t slot;
	if (!decode_handle(handle, TS_HKIND_TREE, TS_MAX_TREES, &slot)) {
		return TS_E_NOT_FOUND;
	}
	if (!g_trees[slot].used || g_trees[slot].handle != handle) {
		return TS_E_NOT_FOUND;
	}
	*out_entry = &g_trees[slot].entry;
	return 0;
}

TS_ENG_API int
ts_table_free_tree(uint64_t handle)
{
	uint32_t slot;
	if (!decode_handle(handle, TS_HKIND_TREE, TS_MAX_TREES, &slot)) {
		return TS_E_NOT_FOUND;
	}
	if (!g_trees[slot].used || g_trees[slot].handle != handle) {
		return TS_E_NOT_FOUND;
	}
	if (g_trees[slot].entry.tree != NULL) {
		ts_tree_delete(g_trees[slot].entry.tree);
	}
	g_trees[slot].used = 0;
	g_trees[slot].handle = 0;
	g_trees[slot].entry.tree = NULL;
	if (g_live_trees > 0) g_live_trees--;
	return 0;
}

TS_ENG_API int
ts_table_add_query(TSQuery *query, uint32_t lang_id, uint64_t *out_handle)
{
	uint32_t i;
	for (i = 0; i < TS_MAX_QUERIES; i++) {
		if (!g_queries[i].used) {
			g_queries[i].used = 1;
			g_queries[i].entry.query = query;
			g_queries[i].entry.lang_id = lang_id;
			g_queries[i].handle = make_handle(TS_HKIND_QUERY, i);
			g_live_queries++;
			*out_handle = g_queries[i].handle;
			return 0;
		}
	}
	return TS_E_LIMIT;
}

TS_ENG_API int
ts_table_get_query(uint64_t handle, ts_query_entry **out_entry)
{
	uint32_t slot;
	if (!decode_handle(handle, TS_HKIND_QUERY, TS_MAX_QUERIES, &slot)) {
		return TS_E_NOT_FOUND;
	}
	if (!g_queries[slot].used || g_queries[slot].handle != handle) {
		return TS_E_NOT_FOUND;
	}
	*out_entry = &g_queries[slot].entry;
	return 0;
}

TS_ENG_API int
ts_table_free_query(uint64_t handle)
{
	uint32_t slot;
	if (!decode_handle(handle, TS_HKIND_QUERY, TS_MAX_QUERIES, &slot)) {
		return TS_E_NOT_FOUND;
	}
	if (!g_queries[slot].used || g_queries[slot].handle != handle) {
		return TS_E_NOT_FOUND;
	}
	if (g_queries[slot].entry.query != NULL) {
		ts_query_delete(g_queries[slot].entry.query);
	}
	g_queries[slot].used = 0;
	g_queries[slot].handle = 0;
	g_queries[slot].entry.query = NULL;
	if (g_live_queries > 0) g_live_queries--;
	return 0;
}
