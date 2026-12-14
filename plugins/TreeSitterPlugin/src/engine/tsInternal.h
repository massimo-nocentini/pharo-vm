/* tsInternal.h -- internal declarations shared across src/engine/ts*.c.
 * Never included by TreeSitterPlugin.c (VM glue). */

#ifndef PHARO_TS_INTERNAL_H
#define PHARO_TS_INTERNAL_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tree_sitter/api.h"
#include "tsEngine.h"

/* Handle kinds encoded in bits 54..55 of a 61-bit SmallInteger handle >= 2^56 */
#define TS_HKIND_PARSER 1u
#define TS_HKIND_TREE   2u
#define TS_HKIND_QUERY  3u

/* Internal handle payloads */
typedef struct ts_parser_entry {
	TSParser *parser;
	uint32_t lang_id;
} ts_parser_entry;

typedef struct ts_tree_entry {
	TSTree *tree;
	uint32_t lang_id;
} ts_tree_entry;

typedef struct ts_query_entry {
	TSQuery *query;
	uint32_t lang_id;
} ts_query_entry;

/* Language descriptor */
typedef struct ts_lang_desc {
	const char *name;
	const TSLanguage *(*fn)(void);
	const unsigned char *highlights;
	size_t highlights_len;
} ts_lang_desc;

/* Clock (tsClock.c) */
TS_ENG_API uint64_t ts_clock_now_us(void);

/* Tracking allocator & emergency OOM guard (tsTrack.c) */
TS_ENG_API void ts_track_install(uint64_t mem_budget);
TS_ENG_API void ts_track_free_ptr(void *ptr);
TS_ENG_API void ts_track_set_budget(uint64_t mem_budget);
TS_ENG_API uint64_t ts_track_get_budget(void);
TS_ENG_API uint64_t ts_track_live_bytes(void);
TS_ENG_API uint64_t ts_track_peak_bytes(void);
TS_ENG_API uint64_t ts_track_alloc_count(void);
TS_ENG_API uint64_t ts_track_free_count(void);
TS_ENG_API uint64_t ts_track_oom_trips(void);
TS_ENG_API void ts_track_reset_counters(void);

/* Epoch-guarded emergency jmp_buf for fresh one-shot allocations (parse_oneshot, query_compile).
 * While armed, if an allocation exceeds hard_cap or real malloc returns NULL,
 * ts_track_oom_trip() longjmps back to the guard and caller calls ts_track_epoch_abort(epoch)
 * to free every block allocated in that epoch. */
TS_ENG_API uint64_t ts_track_epoch_begin(jmp_buf *env, uint64_t hard_cap);
TS_ENG_API void ts_track_epoch_end(void);
TS_ENG_API void ts_track_epoch_abort(uint64_t epoch);

/* Handle tables (tsTable.c) */
TS_ENG_API void ts_table_init(uint64_t session_seed);
TS_ENG_API void ts_table_free_all(void);
TS_ENG_API void ts_table_counts(uint32_t *parsers, uint32_t *trees, uint32_t *queries);

TS_ENG_API int ts_table_add_parser(TSParser *parser, uint32_t lang_id, uint64_t *out_handle);
TS_ENG_API int ts_table_get_parser(uint64_t handle, ts_parser_entry **out_entry);
TS_ENG_API int ts_table_free_parser(uint64_t handle);

TS_ENG_API int ts_table_add_tree(TSTree *tree, uint32_t lang_id, uint64_t *out_handle);
TS_ENG_API int ts_table_get_tree(uint64_t handle, ts_tree_entry **out_entry);
TS_ENG_API int ts_table_free_tree(uint64_t handle);

TS_ENG_API int ts_table_add_query(TSQuery *query, uint32_t lang_id, uint64_t *out_handle);
TS_ENG_API int ts_table_get_query(uint64_t handle, ts_query_entry **out_entry);
TS_ENG_API int ts_table_free_query(uint64_t handle);

/* Language registry (tsLang.c) */
TS_ENG_API void ts_lang_init(void);
TS_ENG_API uint32_t ts_lang_count(void);
TS_ENG_API const ts_lang_desc *ts_lang_at(uint32_t id);
TS_ENG_API int ts_lang_find(const char *name, size_t len, uint32_t *out_id);

/* Linear-time Thompson NFA matcher for #match? / #not-match? query predicates (tsRegex.c).
 * Returns: 1 match, 0 no match, -1 invalid/too-large pattern, -2 step limit, -3 timeout. */
TS_ENG_API int ts_regex_search(const char *pat, size_t pat_len, const char *text, size_t text_len);
TS_ENG_API int ts_regex_search_bounded(
	const char *pat, size_t pat_len, const char *text, size_t text_len,
	uint64_t *steps, uint64_t max_steps, uint64_t start_us, uint64_t timeout_us);

#endif /* PHARO_TS_INTERNAL_H */
