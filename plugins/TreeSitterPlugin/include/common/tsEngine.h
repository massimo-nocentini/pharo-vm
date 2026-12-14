/* tsEngine.h -- pure C11 Tree-sitter engine interface for TreeSitterPlugin.
 *
 * This header is the boundary between the VM glue (src/common/TreeSitterPlugin.c,
 * which includes VM headers and NEVER includes tree_sitter/api.h) and the
 * pure C engine (src/engine/ts*.c, which includes tree_sitter/api.h and NEVER
 * includes VM headers).
 */

#ifndef PHARO_TS_ENGINE_H
#define PHARO_TS_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) || defined(__CYGWIN__)
# define TS_ENG_API
#elif defined(__GNUC__) || defined(__clang__)
# define TS_ENG_API __attribute__((visibility("hidden")))
#else
# define TS_ENG_API
#endif

/* Protocol version reported by primitiveInfo */
#define TS_PROTOCOL_VERSION 1

/* Status codes returned inside answers (never VM primitive failures):
 * 0 = OK; positive values = bounded engine outcomes. */
#define TS_STATUS_OK                0
#define TS_STATUS_TIMEOUT           1
#define TS_STATUS_STEP_LIMIT        2
#define TS_STATUS_MEM_LIMIT         3
#define TS_STATUS_NODE_LIMIT        4
#define TS_STATUS_DEPTH_LIMIT       5
#define TS_STATUS_INPUT_TOO_LARGE   6
#define TS_STATUS_OUTPUT_TOO_LARGE  7
#define TS_STATUS_CAPTURE_LIMIT     8
#define TS_STATUS_QUERY_SYNTAX      9
#define TS_STATUS_QUERY_NODE_TYPE  10
#define TS_STATUS_QUERY_FIELD      11
#define TS_STATUS_QUERY_CAPTURE    12
#define TS_STATUS_QUERY_STRUCTURE  13
#define TS_STATUS_QUERY_LANGUAGE   14
#define TS_STATUS_PARSE_FAILED     15

/* Engine misuse error codes (negative, mapped to VM primitive failure codes) */
#define TS_E_BAD_ARG    (-1001)
#define TS_E_NOT_FOUND  (-1002)
#define TS_E_LIMIT      (-1003)
#define TS_E_NO_MEM     (-1004)
#define TS_E_BAD_EDIT   (-1005)
#define TS_E_MISMATCH   (-1006)

/* Tape record layout: 10 uint32_t words per node (pre-order DFS).
 *   [0] symbolId (low 16) | (fieldId << 16)
 *   [1] flags (low 16)    | (depth << 16)
 *   [2] startByte
 *   [3] endByte
 *   [4] startRow
 *   [5] startCol
 *   [6] endRow
 *   [7] endCol
 *   [8] parentIdx (0xFFFFFFFF for root)
 *   [9] subtreeEndIdx (inclusive pre-order index of last descendant) */
#define TS_TAPE_STRIDE      10u
#define TS_TAPE_NO_PARENT   0xFFFFFFFFu

/* Node flag bits in tape word[1] low 16 bits */
#define TS_NFLAG_NAMED       (1u << 0)
#define TS_NFLAG_ERROR       (1u << 1)
#define TS_NFLAG_MISSING     (1u << 2)
#define TS_NFLAG_EXTRA       (1u << 3)
#define TS_NFLAG_HAS_ERROR   (1u << 4)
#define TS_NFLAG_HAS_CHANGES (1u << 5)

/* Tape extraction flags */
#define TS_TFLAG_NAMED_ONLY  (1u << 0)

/* Changed range record layout: 6 uint32_t words per range.
 *   [0] startByte, [1] endByte, [2] startRow, [3] startCol, [4] endRow, [5] endCol */
#define TS_RANGE_STRIDE      6u

/* Query capture record layout: 10 uint32_t words per capture.
 *   [0] patternIndex
 *   [1] captureIndex
 *   [2] symbolId (low 16) | (nodeFlags << 16)
 *   [3] matchId
 *   [4] startByte
 *   [5] endByte
 *   [6] startRow
 *   [7] startCol
 *   [8] endRow
 *   [9] endCol */
#define TS_CAPTURE_STRIDE    10u

/* Query execution flags */
#define TS_QFLAG_NO_PREDICATES (1u << 0)

/* Default engine limits */
#define TS_DEFAULT_MEM_BUDGET_BYTES  (64u * 1024u * 1024u)
#define TS_DEFAULT_TIMEOUT_MICROS    (5000000u)             /* 5 s */
#define TS_DEFAULT_MAX_STEPS         (2000000u)
#define TS_DEFAULT_MAX_INPUT_BYTES   (16u * 1024u * 1024u)
#define TS_DEFAULT_MAX_QUERY_BYTES   (256u * 1024u)
#define TS_DEFAULT_MAX_NODES         (500000u)
#define TS_DEFAULT_MAX_DEPTH         (4096u)
#define TS_DEFAULT_MAX_CAPTURES      (500000u)
#define TS_DEFAULT_MAX_SEXP_BYTES    (16u * 1024u * 1024u)
#define TS_DEFAULT_MAX_RANGES        (65536u)

/* Handle table capacities */
#define TS_MAX_PARSERS  64u
#define TS_MAX_TREES    256u
#define TS_MAX_QUERIES  256u

/* Edit descriptor (9 uint32_t words, matching WordArray(9)) */
typedef struct ts_edit_spec {
	uint32_t start_byte;
	uint32_t old_end_byte;
	uint32_t new_end_byte;
	uint32_t start_row;
	uint32_t start_col;
	uint32_t old_end_row;
	uint32_t old_end_col;
	uint32_t new_end_row;
	uint32_t new_end_col;
} ts_edit_spec;

typedef struct ts_stats {
	uint64_t live_bytes;
	uint64_t peak_bytes;
	uint64_t alloc_count;
	uint64_t free_count;
	uint32_t live_parsers;
	uint32_t live_trees;
	uint32_t live_queries;
	uint64_t oom_trips;
	uint64_t mem_budget;
	uint64_t timeout_micros;
	uint64_t max_steps;
} ts_stats;

typedef struct ts_lang_info {
	const char *name;
	uint32_t abi_version;
	uint32_t symbol_count;
	uint32_t field_count;
	const char *highlights_query;
	size_t highlights_query_len;
} ts_lang_info;

typedef struct ts_tape_result {
	int status;
	uint32_t node_count;
	int has_error;
	uint32_t *words;   /* owned by caller via ts_engine_free_buf() */
	size_t word_count;
} ts_tape_result;

typedef struct ts_parse_result {
	int status;
	uint64_t tree_handle;
	int has_error;
	uint32_t root_descendant_count;
} ts_parse_result;

typedef struct ts_ranges_result {
	int status;
	uint32_t range_count;
	uint32_t *words;   /* owned by caller via ts_engine_free_buf() */
	size_t word_count;
} ts_ranges_result;

typedef struct ts_sexp_result {
	int status;
	char *bytes;       /* owned by caller via ts_engine_free_buf() */
	size_t byte_len;
} ts_sexp_result;

typedef struct ts_query_compile_result {
	int status;
	uint64_t query_handle;
	uint32_t error_offset;
	uint32_t error_type;
	uint32_t pattern_count;
	uint32_t capture_count;
	char *capture_names_nul;  /* NUL-separated capture names; free via ts_engine_free_buf */
	size_t capture_names_len;
} ts_query_compile_result;

typedef struct ts_query_exec_result {
	int status;
	uint32_t capture_count;
	int did_exceed_match_limit;
	uint32_t *words;   /* owned by caller via ts_engine_free_buf() */
	size_t word_count;
} ts_query_exec_result;

/* Lifecycle & configuration */
TS_ENG_API void ts_engine_init(uint64_t session_seed);
TS_ENG_API void ts_engine_shutdown(void);
TS_ENG_API void ts_engine_free_all(void);
TS_ENG_API void ts_engine_free_buf(void *ptr);

TS_ENG_API uint32_t ts_engine_abi_version(void);
TS_ENG_API uint32_t ts_engine_min_abi_version(void);
TS_ENG_API uint32_t ts_engine_language_count(void);
TS_ENG_API const char *ts_engine_language_name(uint32_t index);

TS_ENG_API int ts_engine_language_info(
	const char *lang_name, size_t lang_name_len,
	ts_lang_info *out_info,
	char **out_sym_names_nul, size_t *out_sym_names_len,
	uint8_t **out_sym_flags, size_t *out_sym_flags_len,
	char **out_field_names_nul, size_t *out_field_names_len);

TS_ENG_API void ts_engine_get_stats(ts_stats *out_stats);
TS_ENG_API int ts_engine_set_budgets(uint64_t mem_budget, uint64_t timeout_micros, uint64_t max_steps);

/* One-shot parse to flat tape (zero persistent handles) */
TS_ENG_API int ts_engine_parse_oneshot(
	const char *lang_name, size_t lang_name_len,
	const uint8_t *source, size_t source_len,
	uint32_t flags, uint32_t max_nodes, uint32_t max_depth,
	ts_tape_result *out);

/* Parser handles */
TS_ENG_API int ts_engine_parser_new(const char *lang_name, size_t lang_name_len, uint64_t *out_handle);
TS_ENG_API int ts_engine_parser_free(uint64_t parser_handle);
TS_ENG_API int ts_engine_parser_parse(
	uint64_t parser_handle,
	uint64_t old_tree_handle, /* 0 for fresh parse */
	const uint8_t *source, size_t source_len,
	ts_parse_result *out);

/* Tree handles */
TS_ENG_API int ts_engine_tree_edit(uint64_t tree_handle, const ts_edit_spec *edit);
TS_ENG_API int ts_engine_tree_changed_ranges(
	uint64_t old_tree_handle, uint64_t new_tree_handle,
	uint32_t max_ranges, ts_ranges_result *out);
TS_ENG_API int ts_engine_tree_tape(
	uint64_t tree_handle, uint32_t flags,
	uint32_t start_byte, uint32_t end_byte,
	uint32_t max_nodes, uint32_t max_depth,
	ts_tape_result *out);
TS_ENG_API int ts_engine_tree_sexp(uint64_t tree_handle, uint32_t max_bytes, ts_sexp_result *out);
TS_ENG_API int ts_engine_tree_node_at(
	uint64_t tree_handle, uint32_t start_byte, uint32_t end_byte,
	int named_only, int *out_found, uint32_t out_record[TS_TAPE_STRIDE]);
TS_ENG_API int ts_engine_tree_free(uint64_t tree_handle);

/* Query handles */
TS_ENG_API int ts_engine_query_compile(
	const char *lang_name, size_t lang_name_len,
	const uint8_t *pattern, size_t pattern_len,
	ts_query_compile_result *out);
TS_ENG_API int ts_engine_query_exec(
	uint64_t query_handle, uint64_t tree_handle,
	const uint8_t *source, size_t source_len,
	uint32_t start_byte, uint32_t end_byte,
	uint32_t flags, uint32_t max_captures,
	ts_query_exec_result *out);
TS_ENG_API int ts_engine_query_free(uint64_t query_handle);

#endif /* PHARO_TS_ENGINE_H */
