/* tsEngine.c -- pure C11 Tree-sitter engine implementation for TreeSitterPlugin.
 *
 * Includes tree_sitter/api.h; NEVER includes Pharo VM headers.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "tsInternal.h"

static uint64_t g_timeout_micros = TS_DEFAULT_TIMEOUT_MICROS;
static uint64_t g_max_steps = TS_DEFAULT_MAX_STEPS;
static int g_inited = 0;

/* Progress guard shared by parse & query execution */
typedef struct ts_progress_ctx {
	uint64_t start_us;
	uint64_t timeout_us;
	uint64_t max_steps;
	uint64_t mem_budget;
	uint64_t steps;
	int cancel_status;
} ts_progress_ctx;

static bool
parse_progress_cb(TSParseState *state)
{
	ts_progress_ctx *ctx = (ts_progress_ctx *)state->payload;
	ctx->steps++;
	if (ctx->max_steps > 0 && ctx->steps > ctx->max_steps) {
		ctx->cancel_status = TS_STATUS_STEP_LIMIT;
		return true;
	}
	if (ctx->mem_budget > 0 && ts_track_live_bytes() > ctx->mem_budget) {
		ctx->cancel_status = TS_STATUS_MEM_LIMIT;
		return true;
	}
	if (ctx->timeout_us > 0 && (ctx->steps & 3u) == 0u) {
		uint64_t now = ts_clock_now_us();
		if (now >= ctx->start_us && (now - ctx->start_us) > ctx->timeout_us) {
			ctx->cancel_status = TS_STATUS_TIMEOUT;
			return true;
		}
	}
	return false;
}

static bool
query_progress_cb(TSQueryCursorState *state)
{
	ts_progress_ctx *ctx = (ts_progress_ctx *)state->payload;
	ctx->steps++;
	if (ctx->max_steps > 0 && ctx->steps > ctx->max_steps) {
		ctx->cancel_status = TS_STATUS_STEP_LIMIT;
		return true;
	}
	if (ctx->mem_budget > 0 && ts_track_live_bytes() > ctx->mem_budget) {
		ctx->cancel_status = TS_STATUS_MEM_LIMIT;
		return true;
	}
	if (ctx->timeout_us > 0 && (ctx->steps & 3u) == 0u) {
		uint64_t now = ts_clock_now_us();
		if (now >= ctx->start_us && (now - ctx->start_us) > ctx->timeout_us) {
			ctx->cancel_status = TS_STATUS_TIMEOUT;
			return true;
		}
	}
	return false;
}

/* TSInput reader over a contiguous UTF-8 byte buffer */
typedef struct ts_buf_input {
	const uint8_t *data;
	uint32_t len;
} ts_buf_input;

static const char *
buf_input_read(void *payload, uint32_t byte_index, TSPoint position, uint32_t *bytes_read)
{
	const ts_buf_input *in = (const ts_buf_input *)payload;
	(void)position;
	if (byte_index >= in->len) {
		*bytes_read = 0;
		return NULL;
	}
	*bytes_read = in->len - byte_index;
	return (const char *)(in->data + byte_index);
}

static uint32_t
node_flags_of(TSNode node)
{
	uint32_t f = 0;
	if (ts_node_is_named(node))    f |= TS_NFLAG_NAMED;
	if (ts_node_is_error(node))    f |= TS_NFLAG_ERROR;
	if (ts_node_is_missing(node))  f |= TS_NFLAG_MISSING;
	if (ts_node_is_extra(node))    f |= TS_NFLAG_EXTRA;
	if (ts_node_has_error(node))   f |= TS_NFLAG_HAS_ERROR;
	if (ts_node_has_changes(node)) f |= TS_NFLAG_HAS_CHANGES;
	return f;
}

static void
fill_node_record(TSNode node, uint16_t field_id, uint32_t depth, uint32_t parent_idx,
                 uint32_t subtree_end_idx, uint32_t out[TS_TAPE_STRIDE])
{
	uint16_t sym = (uint16_t)ts_node_symbol(node);
	uint32_t flags = node_flags_of(node);
	TSPoint sp = ts_node_start_point(node);
	TSPoint ep = ts_node_end_point(node);
	uint32_t d = (depth > 0xFFFFu) ? 0xFFFFu : depth;

	out[0] = (uint32_t)sym | ((uint32_t)field_id << 16);
	out[1] = (flags & 0xFFFFu) | (d << 16);
	out[2] = ts_node_start_byte(node);
	out[3] = ts_node_end_byte(node);
	out[4] = sp.row;
	out[5] = sp.column;
	out[6] = ep.row;
	out[7] = ep.column;
	out[8] = parent_idx;
	out[9] = subtree_end_idx;
}

/* Iterative DFS tape export using TSTreeCursor (never recurses on the C stack). */
typedef struct ts_walk_frame {
	uint32_t emitted_idx;   /* tape index if emitted, else TS_TAPE_NO_PARENT */
	uint32_t parent_emitted;/* nearest emitted ancestor index */
} ts_walk_frame;

static int
export_tree_tape(const TSTree *tree, uint32_t flags,
                 uint32_t start_byte, uint32_t end_byte,
                 uint32_t max_nodes, uint32_t max_depth,
                 ts_tape_result *out)
{
	TSNode root;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	TSTreeCursor cursor;
	ts_walk_frame * volatile stack = NULL;
	uint32_t stack_cap = 0;
	uint32_t depth = 0;
	uint32_t * volatile words = NULL;
	uint32_t node_cap = 0;
	uint32_t node_count = 0;
	int named_only = (flags & TS_TFLAG_NAMED_ONLY) != 0u;
	int use_range = !(start_byte == 0u && end_byte == 0u);
	int status = TS_STATUS_OK;
	uint64_t budget;

	memset(out, 0, sizeof(*out));
	if (end_byte < start_byte) {
		return TS_E_BAD_ARG;
	}
	if (max_nodes == 0 || max_nodes > TS_DEFAULT_MAX_NODES) {
		max_nodes = TS_DEFAULT_MAX_NODES;
	}
	if (max_depth == 0 || max_depth > TS_DEFAULT_MAX_DEPTH) {
		max_depth = TS_DEFAULT_MAX_DEPTH;
	}

	root = ts_tree_root_node(tree);
	if (ts_node_is_null(root)) {
		out->status = TS_STATUS_OK;
		return 0;
	}
	out->has_error = ts_node_has_error(root) ? 1 : 0;

	/* Empty non-zero range [N, N) produces 0 nodes immediately */
	if (use_range && start_byte == end_byte) {
		out->status = TS_STATUS_OK;
		return 0;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	stack_cap = (max_depth < 64u) ? (max_depth + 2u) : 64u;
	stack = (ts_walk_frame *)malloc((size_t)stack_cap * sizeof(ts_walk_frame));
	node_cap = 64u;
	words = (uint32_t *)malloc((size_t)node_cap * TS_TAPE_STRIDE * sizeof(uint32_t));
	if (stack == NULL || words == NULL) {
		free(stack);
		free(words);
		return TS_E_NO_MEM;
	}

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		free(stack);
		free(words);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	epoch = ts_track_epoch_begin(&oom_env, budget);

	cursor = ts_tree_cursor_new(root);

	for (;;) {
		TSNode node = ts_tree_cursor_current_node(&cursor);
		int skip_subtree = 0;
		uint32_t parent_emitted = (depth == 0) ? TS_TAPE_NO_PARENT : stack[depth - 1].parent_emitted;
		uint32_t emitted_idx = TS_TAPE_NO_PARENT;

		if (use_range) {
			uint32_t sb = ts_node_start_byte(node);
			uint32_t eb = ts_node_end_byte(node);
			if (eb <= start_byte || sb >= end_byte) {
				skip_subtree = 1;
			}
		}

		if (!skip_subtree) {
			int emit = (!named_only) || ts_node_is_named(node) || ts_node_is_error(node) || ts_node_is_missing(node);
			if (emit) {
				if (node_count >= max_nodes) {
					status = TS_STATUS_NODE_LIMIT;
					break;
				}
				if (node_count >= node_cap) {
					uint32_t new_cap = (node_cap > max_nodes / 2u) ? max_nodes : (node_cap * 2u);
					uint32_t *nw;
					if (new_cap <= node_cap) new_cap = max_nodes;
					nw = (uint32_t *)realloc(words, (size_t)new_cap * TS_TAPE_STRIDE * sizeof(uint32_t));
					if (nw == NULL) {
						ts_track_epoch_end();
						ts_tree_cursor_delete(&cursor);
						free(stack);
						free(words);
						return TS_E_NO_MEM;
					}
					words = nw;
					node_cap = new_cap;
				}
				emitted_idx = node_count;
				fill_node_record(node,
				                 (uint16_t)ts_tree_cursor_current_field_id(&cursor),
				                 depth,
				                 parent_emitted,
				                 emitted_idx,
				                 words + ((size_t)emitted_idx * TS_TAPE_STRIDE));
				node_count++;
			}

			/* Push frame before descending */
			if (depth >= stack_cap) {
				uint32_t new_sc = stack_cap * 2u;
				ts_walk_frame *ns;
				if (new_sc > max_depth + 2u) new_sc = max_depth + 2u;
				ns = (ts_walk_frame *)realloc(stack, (size_t)new_sc * sizeof(ts_walk_frame));
				if (ns == NULL) {
					ts_track_epoch_end();
					ts_tree_cursor_delete(&cursor);
					free(stack);
					free(words);
					return TS_E_NO_MEM;
				}
				stack = ns;
				stack_cap = new_sc;
			}
			stack[depth].emitted_idx = emitted_idx;
			stack[depth].parent_emitted = (emitted_idx != TS_TAPE_NO_PARENT) ? emitted_idx : parent_emitted;

			if (ts_tree_cursor_goto_first_child(&cursor)) {
				if (depth + 1u >= max_depth) {
					status = TS_STATUS_DEPTH_LIMIT;
					break;
				}
				depth++;
				continue;
			}
			/* Leaf: finalize subtreeEndIdx (already == emitted_idx) */
		}

		/* Advance to next sibling, or climb up finalizing subtreeEndIdx */
		for (;;) {
			if (depth == 0) {
				goto walk_done;
			}
			if (ts_tree_cursor_goto_next_sibling(&cursor)) {
				break;
			}
			if (!ts_tree_cursor_goto_parent(&cursor)) {
				goto walk_done;
			}
			depth--;
			if (stack[depth].emitted_idx != TS_TAPE_NO_PARENT && node_count > 0) {
				words[(size_t)stack[depth].emitted_idx * TS_TAPE_STRIDE + 9u] = node_count - 1u;
			}
		}
	}

walk_done:
	/* Finalize any open frames on early stop (node_limit / depth_limit) */
	if (node_count > 0) {
		uint32_t d;
		for (d = 0; d < depth && d < stack_cap; d++) {
			if (stack[d].emitted_idx != TS_TAPE_NO_PARENT) {
				words[(size_t)stack[d].emitted_idx * TS_TAPE_STRIDE + 9u] = node_count - 1u;
			}
		}
		if (depth < stack_cap && stack[depth].emitted_idx != TS_TAPE_NO_PARENT) {
			words[(size_t)stack[depth].emitted_idx * TS_TAPE_STRIDE + 9u] = node_count - 1u;
		}
	}

	ts_track_epoch_end();
	ts_tree_cursor_delete(&cursor);
	free(stack);

	out->status = status;
	if (status != TS_STATUS_OK) {
		free(words);
		out->node_count = 0;
		out->words = NULL;
		out->word_count = 0;
		return 0;
	}
	out->node_count = node_count;
	out->words = words;
	out->word_count = (size_t)node_count * TS_TAPE_STRIDE;
	return 0;
}

/*** Lifecycle & metadata ***/

TS_ENG_API void
ts_engine_init(uint64_t session_seed)
{
	ts_track_install(TS_DEFAULT_MEM_BUDGET_BYTES);
	ts_lang_init();
	ts_table_init(session_seed);
	g_timeout_micros = TS_DEFAULT_TIMEOUT_MICROS;
	g_max_steps = TS_DEFAULT_MAX_STEPS;
	g_inited = 1;
}

TS_ENG_API void
ts_engine_shutdown(void)
{
	ts_table_free_all();
	g_inited = 0;
}

TS_ENG_API void
ts_engine_free_all(void)
{
	ts_table_free_all();
}

TS_ENG_API void
ts_engine_free_buf(void *ptr)
{
	free(ptr);
}

TS_ENG_API uint32_t
ts_engine_abi_version(void)
{
	return TREE_SITTER_LANGUAGE_VERSION;
}

TS_ENG_API uint32_t
ts_engine_min_abi_version(void)
{
	return TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION;
}

TS_ENG_API uint32_t
ts_engine_language_count(void)
{
	return ts_lang_count();
}

TS_ENG_API const char *
ts_engine_language_name(uint32_t index)
{
	const ts_lang_desc *d = ts_lang_at(index);
	return d ? d->name : NULL;
}

TS_ENG_API int
ts_engine_language_info(
	const char *lang_name, size_t lang_name_len,
	ts_lang_info *out_info,
	char **out_sym_names_nul, size_t *out_sym_names_len,
	uint8_t **out_sym_flags, size_t *out_sym_flags_len,
	char **out_field_names_nul, size_t *out_field_names_len)
{
	uint32_t lang_id;
	const ts_lang_desc *desc;
	const TSLanguage *lang;
	uint32_t sym_count;
	uint32_t field_count;
	uint32_t i;
	size_t sym_bytes = 0;
	size_t field_bytes = 0;
	char *sym_buf = NULL;
	uint8_t *flag_buf = NULL;
	char *field_buf = NULL;
	size_t pos;

	if (ts_lang_find(lang_name, lang_name_len, &lang_id) != 0) {
		return TS_E_NOT_FOUND;
	}
	desc = ts_lang_at(lang_id);
	lang = desc->fn();
	sym_count = ts_language_symbol_count(lang);
	field_count = ts_language_field_count(lang);

	for (i = 0; i < sym_count; i++) {
		const char *s = ts_language_symbol_name(lang, (TSSymbol)i);
		sym_bytes += (s ? strlen(s) : 0u) + 1u;
	}
	/* Field IDs are 1..field_count (0 is "no field", encoded as empty string) */
	field_bytes = 1u; /* slot 0 = "" */
	for (i = 1; i <= field_count; i++) {
		const char *f = ts_language_field_name_for_id(lang, (TSFieldId)i);
		field_bytes += (f ? strlen(f) : 0u) + 1u;
	}

	sym_buf = (char *)malloc(sym_bytes ? sym_bytes : 1u);
	flag_buf = (uint8_t *)malloc(sym_count ? sym_count : 1u);
	field_buf = (char *)malloc(field_bytes ? field_bytes : 1u);
	if (!sym_buf || !flag_buf || !field_buf) {
		free(sym_buf);
		free(flag_buf);
		free(field_buf);
		return TS_E_NO_MEM;
	}

	pos = 0;
	for (i = 0; i < sym_count; i++) {
		const char *s = ts_language_symbol_name(lang, (TSSymbol)i);
		size_t slen = s ? strlen(s) : 0u;
		TSSymbolType st = ts_language_symbol_type(lang, (TSSymbol)i);
		if (slen > 0) memcpy(sym_buf + pos, s, slen);
		sym_buf[pos + slen] = '\0';
		pos += slen + 1u;
		flag_buf[i] = (uint8_t)st;
	}

	pos = 0;
	field_buf[pos++] = '\0'; /* fieldId 0 */
	for (i = 1; i <= field_count; i++) {
		const char *f = ts_language_field_name_for_id(lang, (TSFieldId)i);
		size_t flen = f ? strlen(f) : 0u;
		if (flen > 0) memcpy(field_buf + pos, f, flen);
		field_buf[pos + flen] = '\0';
		pos += flen + 1u;
	}

	out_info->name = desc->name;
	out_info->abi_version = ts_language_abi_version(lang);
	out_info->symbol_count = sym_count;
	out_info->field_count = field_count;
	out_info->highlights_query = (const char *)desc->highlights;
	out_info->highlights_query_len = desc->highlights_len;

	*out_sym_names_nul = sym_buf;
	*out_sym_names_len = sym_bytes;
	*out_sym_flags = flag_buf;
	*out_sym_flags_len = sym_count;
	*out_field_names_nul = field_buf;
	*out_field_names_len = field_bytes;
	return 0;
}

TS_ENG_API void
ts_engine_get_stats(ts_stats *out_stats)
{
	memset(out_stats, 0, sizeof(*out_stats));
	out_stats->live_bytes = ts_track_live_bytes();
	out_stats->peak_bytes = ts_track_peak_bytes();
	out_stats->alloc_count = ts_track_alloc_count();
	out_stats->free_count = ts_track_free_count();
	ts_table_counts(&out_stats->live_parsers, &out_stats->live_trees, &out_stats->live_queries);
	out_stats->oom_trips = ts_track_oom_trips();
	out_stats->mem_budget = ts_track_get_budget();
	out_stats->timeout_micros = g_timeout_micros;
	out_stats->max_steps = g_max_steps;
}

TS_ENG_API int
ts_engine_set_budgets(uint64_t mem_budget, uint64_t timeout_micros, uint64_t max_steps)
{
	/* Minimum sane budget: 64 KB if non-zero (0 = keep default) */
	if (mem_budget == 0) {
		mem_budget = TS_DEFAULT_MEM_BUDGET_BYTES;
	}
	if (mem_budget > (1ULL << 34)) {
		return TS_E_BAD_ARG;
	}
	ts_track_set_budget(mem_budget);
	g_timeout_micros = (timeout_micros == 0) ? TS_DEFAULT_TIMEOUT_MICROS : timeout_micros;
	g_max_steps = (max_steps == 0) ? TS_DEFAULT_MAX_STEPS : max_steps;
	return 0;
}

/*** One-shot parse to tape ***/

TS_ENG_API int
ts_engine_parse_oneshot(
	const char *lang_name, size_t lang_name_len,
	const uint8_t *source, size_t source_len,
	uint32_t flags, uint32_t max_nodes, uint32_t max_depth,
	ts_tape_result *out)
{
	uint32_t lang_id;
	const ts_lang_desc *desc;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	TSParser * volatile parser = NULL;
	TSTree * volatile tree = NULL;
	ts_buf_input buf_in;
	ts_progress_ctx pctx;
	TSInput ts_in;
	TSParseOptions opts;
	uint64_t budget;
	uint64_t hard_cap;
	int rc;

	memset(out, 0, sizeof(*out));
	if (!g_inited) {
		ts_engine_init(0x12345678ULL);
	}
	if (ts_lang_find(lang_name, lang_name_len, &lang_id) != 0) {
		return TS_E_NOT_FOUND;
	}
	if (source_len > TS_DEFAULT_MAX_INPUT_BYTES || source_len > UINT32_MAX) {
		out->status = TS_STATUS_INPUT_TOO_LARGE;
		return 0;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	desc = ts_lang_at(lang_id);
	{
		uint64_t margin = budget / 4u;
		if (margin > (2ULL << 20)) margin = (2ULL << 20);
		hard_cap = (budget > 0 && budget < UINT64_MAX - margin) ? (budget + margin) : budget;
	}

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	epoch = ts_track_epoch_begin(&oom_env, hard_cap);

	parser = ts_parser_new();
	if (!parser || !ts_parser_set_language(parser, desc->fn())) {
		if (parser) ts_parser_delete(parser);
		ts_track_epoch_end();
		out->status = TS_STATUS_PARSE_FAILED;
		return 0;
	}

	buf_in.data = source;
	buf_in.len = (uint32_t)source_len;
	ts_in.payload = &buf_in;
	ts_in.read = buf_input_read;
	ts_in.encoding = TSInputEncodingUTF8;
	ts_in.decode = NULL;

	pctx.start_us = ts_clock_now_us();
	pctx.timeout_us = g_timeout_micros;
	pctx.max_steps = g_max_steps;
	pctx.mem_budget = budget;
	pctx.steps = 0;
	pctx.cancel_status = TS_STATUS_OK;

	opts.payload = &pctx;
	opts.progress_callback = parse_progress_cb;

	tree = ts_parser_parse_with_options(parser, NULL, ts_in, opts);
	ts_track_epoch_end();

	if (tree == NULL) {
		ts_parser_delete(parser);
		out->status = (pctx.cancel_status != TS_STATUS_OK) ? pctx.cancel_status : TS_STATUS_PARSE_FAILED;
		return 0;
	}

	rc = export_tree_tape(tree, flags, 0u, 0u, max_nodes, max_depth, out);
	ts_tree_delete(tree);
	ts_parser_delete(parser);
	return rc;
}

/*** Parser handles ***/

TS_ENG_API int
ts_engine_parser_new(const char *lang_name, size_t lang_name_len, uint64_t *out_handle)
{
	uint32_t lang_id;
	const ts_lang_desc *desc;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	TSParser * volatile parser = NULL;
	uint64_t budget;
	int rc;

	if (!g_inited) {
		ts_engine_init(0x12345678ULL);
	}
	if (ts_lang_find(lang_name, lang_name_len, &lang_id) != 0) {
		return TS_E_NOT_FOUND;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		return TS_E_NO_MEM;
	}
	desc = ts_lang_at(lang_id);

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		return TS_E_NO_MEM;
	}
	epoch = ts_track_epoch_begin(&oom_env, budget);
	parser = ts_parser_new();
	if (parser == NULL) {
		ts_track_epoch_end();
		return TS_E_NO_MEM;
	}
	if (!ts_parser_set_language(parser, desc->fn())) {
		ts_track_epoch_end();
		ts_parser_delete(parser);
		return TS_E_BAD_ARG;
	}
	ts_track_epoch_end();

	rc = ts_table_add_parser(parser, lang_id, out_handle);
	if (rc != 0) {
		ts_parser_delete(parser);
		return rc;
	}
	return 0;
}

TS_ENG_API int
ts_engine_parser_free(uint64_t parser_handle)
{
	return ts_table_free_parser(parser_handle);
}

TS_ENG_API int
ts_engine_parser_parse(
	uint64_t parser_handle,
	uint64_t old_tree_handle,
	const uint8_t *source, size_t source_len,
	ts_parse_result *out)
{
	ts_parser_entry *pe;
	ts_tree_entry *old_te = NULL;
	ts_buf_input buf_in;
	ts_progress_ctx pctx;
	TSInput ts_in;
	TSParseOptions opts;
	TSTree *tree;
	uint64_t budget;
	int rc;

	memset(out, 0, sizeof(*out));
	rc = ts_table_get_parser(parser_handle, &pe);
	if (rc != 0) {
		return rc;
	}
	if (old_tree_handle != 0) {
		rc = ts_table_get_tree(old_tree_handle, &old_te);
		if (rc != 0) {
			return rc;
		}
		if (old_te->lang_id != pe->lang_id) {
			return TS_E_MISMATCH;
		}
	}
	if (source_len > TS_DEFAULT_MAX_INPUT_BYTES || source_len > UINT32_MAX) {
		out->status = TS_STATUS_INPUT_TOO_LARGE;
		return 0;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	buf_in.data = source;
	buf_in.len = (uint32_t)source_len;
	ts_in.payload = &buf_in;
	ts_in.read = buf_input_read;
	ts_in.encoding = TSInputEncodingUTF8;
	ts_in.decode = NULL;

	pctx.start_us = ts_clock_now_us();
	pctx.timeout_us = g_timeout_micros;
	pctx.max_steps = g_max_steps;
	pctx.mem_budget = budget;
	pctx.steps = 0;
	pctx.cancel_status = TS_STATUS_OK;

	opts.payload = &pctx;
	opts.progress_callback = parse_progress_cb;

	tree = ts_parser_parse_with_options(pe->parser, old_te ? old_te->tree : NULL, ts_in, opts);
	if (tree == NULL) {
		/* Reset parser state after cancellation so subsequent parses start clean */
		ts_parser_reset(pe->parser);
		out->status = (pctx.cancel_status != TS_STATUS_OK) ? pctx.cancel_status : TS_STATUS_PARSE_FAILED;
		return 0;
	}
	if (budget > 0 && ts_track_live_bytes() > budget) {
		ts_tree_delete(tree);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	rc = ts_table_add_tree(tree, pe->lang_id, &out->tree_handle);
	if (rc != 0) {
		ts_tree_delete(tree);
		return rc;
	}
	{
		TSNode root = ts_tree_root_node(tree);
		out->status = TS_STATUS_OK;
		out->has_error = ts_node_has_error(root) ? 1 : 0;
		out->root_descendant_count = ts_node_descendant_count(root);
	}
	return 0;
}

/*** Tree handles ***/

static int
point_le(TSPoint a, TSPoint b)
{
	return (a.row < b.row) || (a.row == b.row && a.column <= b.column);
}

TS_ENG_API int
ts_engine_tree_edit(uint64_t tree_handle, const ts_edit_spec *edit)
{
	ts_tree_entry *te;
	TSInputEdit ts_edit;
	int rc;

	if (edit == NULL) {
		return TS_E_BAD_ARG;
	}
	rc = ts_table_get_tree(tree_handle, &te);
	if (rc != 0) {
		return rc;
	}
	ts_edit.start_byte = edit->start_byte;
	ts_edit.old_end_byte = edit->old_end_byte;
	ts_edit.new_end_byte = edit->new_end_byte;
	ts_edit.start_point.row = edit->start_row;
	ts_edit.start_point.column = edit->start_col;
	ts_edit.old_end_point.row = edit->old_end_row;
	ts_edit.old_end_point.column = edit->old_end_col;
	ts_edit.new_end_point.row = edit->new_end_row;
	ts_edit.new_end_point.column = edit->new_end_col;

	/* Enforce tree-sitter's required TSInputEdit invariants */
	if (ts_edit.start_byte > ts_edit.old_end_byte ||
	    ts_edit.start_byte > ts_edit.new_end_byte ||
	    !point_le(ts_edit.start_point, ts_edit.old_end_point) ||
	    !point_le(ts_edit.start_point, ts_edit.new_end_point)) {
		return TS_E_BAD_EDIT;
	}
	ts_tree_edit(te->tree, &ts_edit);
	return 0;
}

TS_ENG_API int
ts_engine_tree_changed_ranges(
	uint64_t old_tree_handle, uint64_t new_tree_handle,
	uint32_t max_ranges, ts_ranges_result *out)
{
	ts_tree_entry *old_te;
	ts_tree_entry *new_te;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	TSRange * volatile ranges = NULL;
	uint32_t count = 0;
	uint32_t i;
	uint32_t *words;
	uint64_t budget;
	int rc;

	memset(out, 0, sizeof(*out));
	rc = ts_table_get_tree(old_tree_handle, &old_te);
	if (rc != 0) return rc;
	rc = ts_table_get_tree(new_tree_handle, &new_te);
	if (rc != 0) return rc;
	if (old_te->lang_id != new_te->lang_id) {
		return TS_E_MISMATCH;
	}
	if (max_ranges == 0 || max_ranges > TS_DEFAULT_MAX_RANGES) {
		max_ranges = TS_DEFAULT_MAX_RANGES;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	epoch = ts_track_epoch_begin(&oom_env, budget);
	ranges = ts_tree_get_changed_ranges(old_te->tree, new_te->tree, &count);
	ts_track_epoch_end();

	if (count > max_ranges) {
		if (ranges) ts_track_free_ptr(ranges);
		out->status = TS_STATUS_OUTPUT_TOO_LARGE;
		out->range_count = count;
		return 0;
	}
	if (count == 0) {
		if (ranges) ts_track_free_ptr(ranges);
		out->status = TS_STATUS_OK;
		return 0;
	}
	words = (uint32_t *)malloc((size_t)count * TS_RANGE_STRIDE * sizeof(uint32_t));
	if (!words) {
		if (ranges) ts_track_free_ptr(ranges);
		return TS_E_NO_MEM;
	}
	for (i = 0; i < count; i++) {
		uint32_t *w = words + ((size_t)i * TS_RANGE_STRIDE);
		w[0] = ranges[i].start_byte;
		w[1] = ranges[i].end_byte;
		w[2] = ranges[i].start_point.row;
		w[3] = ranges[i].start_point.column;
		w[4] = ranges[i].end_point.row;
		w[5] = ranges[i].end_point.column;
	}
	if (ranges) ts_track_free_ptr(ranges);
	out->status = TS_STATUS_OK;
	out->range_count = count;
	out->words = words;
	out->word_count = (size_t)count * TS_RANGE_STRIDE;
	return 0;
}

TS_ENG_API int
ts_engine_tree_tape(
	uint64_t tree_handle, uint32_t flags,
	uint32_t start_byte, uint32_t end_byte,
	uint32_t max_nodes, uint32_t max_depth,
	ts_tape_result *out)
{
	ts_tree_entry *te;
	int rc = ts_table_get_tree(tree_handle, &te);
	if (rc != 0) return rc;
	return export_tree_tape(te->tree, flags, start_byte, end_byte, max_nodes, max_depth, out);
}

TS_ENG_API int
ts_engine_tree_sexp(uint64_t tree_handle, uint32_t max_bytes, ts_sexp_result *out)
{
	ts_tree_entry *te;
	TSNode root;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	char * volatile s = NULL;
	size_t len;
	char *copy;
	uint64_t budget;
	int rc;

	memset(out, 0, sizeof(*out));
	rc = ts_table_get_tree(tree_handle, &te);
	if (rc != 0) return rc;
	if (max_bytes == 0 || max_bytes > TS_DEFAULT_MAX_SEXP_BYTES) {
		max_bytes = TS_DEFAULT_MAX_SEXP_BYTES;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	root = ts_tree_root_node(te->tree);

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	epoch = ts_track_epoch_begin(&oom_env, budget);
	s = ts_node_string(root);
	ts_track_epoch_end();

	if (s == NULL) {
		return TS_E_NO_MEM;
	}
	len = strlen(s);
	if (len > (size_t)max_bytes) {
		ts_track_free_ptr(s);
		out->status = TS_STATUS_OUTPUT_TOO_LARGE;
		out->byte_len = len;
		return 0;
	}
	copy = (char *)malloc(len + 1u);
	if (!copy) {
		ts_track_free_ptr(s);
		return TS_E_NO_MEM;
	}
	memcpy(copy, s, len + 1u);
	ts_track_free_ptr(s);
	out->status = TS_STATUS_OK;
	out->bytes = copy;
	out->byte_len = len;
	return 0;
}

TS_ENG_API int
ts_engine_tree_node_at(
	uint64_t tree_handle, uint32_t start_byte, uint32_t end_byte,
	int named_only, int *out_found, uint32_t out_record[TS_TAPE_STRIDE])
{
	ts_tree_entry *te;
	TSNode root;
	TSNode found;
	int rc;

	*out_found = 0;
	if (end_byte < start_byte) {
		return TS_E_BAD_ARG;
	}
	rc = ts_table_get_tree(tree_handle, &te);
	if (rc != 0) return rc;
	root = ts_tree_root_node(te->tree);
	if (ts_node_is_null(root)) {
		return 0;
	}
	found = named_only
		? ts_node_named_descendant_for_byte_range(root, start_byte, end_byte)
		: ts_node_descendant_for_byte_range(root, start_byte, end_byte);
	if (ts_node_is_null(found)) {
		return 0;
	}
	fill_node_record(found, 0u, 0u, TS_TAPE_NO_PARENT, 0u, out_record);
	*out_found = 1;
	return 0;
}

TS_ENG_API int
ts_engine_tree_free(uint64_t tree_handle)
{
	return ts_table_free_tree(tree_handle);
}

/*** Query handles & execution ***/

static int
map_query_error(TSQueryError err)
{
	switch (err) {
	case TSQueryErrorNone:      return TS_STATUS_OK;
	case TSQueryErrorSyntax:    return TS_STATUS_QUERY_SYNTAX;
	case TSQueryErrorNodeType:  return TS_STATUS_QUERY_NODE_TYPE;
	case TSQueryErrorField:     return TS_STATUS_QUERY_FIELD;
	case TSQueryErrorCapture:   return TS_STATUS_QUERY_CAPTURE;
	case TSQueryErrorStructure: return TS_STATUS_QUERY_STRUCTURE;
	case TSQueryErrorLanguage:  return TS_STATUS_QUERY_LANGUAGE;
	default:                    return TS_STATUS_QUERY_SYNTAX;
	}
}

TS_ENG_API int
ts_engine_query_compile(
	const char *lang_name, size_t lang_name_len,
	const uint8_t *pattern, size_t pattern_len,
	ts_query_compile_result *out)
{
	uint32_t lang_id;
	const ts_lang_desc *desc;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	TSQuery * volatile q = NULL;
	uint32_t err_offset = 0;
	TSQueryError err_type = TSQueryErrorNone;
	uint64_t budget;
	uint64_t hard_cap;
	uint32_t cap_count;
	uint32_t i;
	size_t names_len = 0;
	char *names_buf = NULL;
	size_t pos;
	int rc;

	memset(out, 0, sizeof(*out));
	if (!g_inited) {
		ts_engine_init(0x12345678ULL);
	}
	if (ts_lang_find(lang_name, lang_name_len, &lang_id) != 0) {
		return TS_E_NOT_FOUND;
	}
	if (pattern_len > TS_DEFAULT_MAX_QUERY_BYTES || pattern_len > UINT32_MAX) {
		out->status = TS_STATUS_INPUT_TOO_LARGE;
		return 0;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	desc = ts_lang_at(lang_id);
	{
		uint64_t margin = budget / 4u;
		if (margin > (2ULL << 20)) margin = (2ULL << 20);
		hard_cap = (budget > 0 && budget < UINT64_MAX - margin) ? (budget + margin) : budget;
	}

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	epoch = ts_track_epoch_begin(&oom_env, hard_cap);
	q = ts_query_new(desc->fn(), (const char *)pattern, (uint32_t)pattern_len, &err_offset, &err_type);
	ts_track_epoch_end();

	if (q == NULL) {
		out->status = map_query_error(err_type);
		out->error_offset = err_offset;
		out->error_type = (uint32_t)err_type;
		return 0;
	}

	cap_count = ts_query_capture_count(q);
	for (i = 0; i < cap_count; i++) {
		uint32_t clen = 0;
		(void)ts_query_capture_name_for_id(q, i, &clen);
		names_len += (size_t)clen + 1u;
	}
	names_buf = (char *)malloc(names_len ? names_len : 1u);
	if (!names_buf) {
		ts_query_delete(q);
		return TS_E_NO_MEM;
	}
	pos = 0;
	for (i = 0; i < cap_count; i++) {
		uint32_t clen = 0;
		const char *cname = ts_query_capture_name_for_id(q, i, &clen);
		if (clen > 0 && cname) memcpy(names_buf + pos, cname, clen);
		names_buf[pos + clen] = '\0';
		pos += (size_t)clen + 1u;
	}

	rc = ts_table_add_query(q, lang_id, &out->query_handle);
	if (rc != 0) {
		free(names_buf);
		ts_query_delete(q);
		return rc;
	}

	out->status = TS_STATUS_OK;
	out->pattern_count = ts_query_pattern_count(q);
	out->capture_count = cap_count;
	out->capture_names_nul = names_buf;
	out->capture_names_len = names_len;
	return 0;
}

/* Evaluate standard tree-sitter predicates (#eq?, #not-eq?, #any-of?, #not-any-of?,
 * #match?, #not-match?) for a match against source bytes. */
static int
capture_slice(const TSQueryMatch *match, uint32_t cap_id,
              const uint8_t *source, size_t source_len,
              const char **out_ptr, size_t *out_len)
{
	uint16_t i;
	for (i = 0; i < match->capture_count; i++) {
		if (match->captures[i].index == cap_id) {
			uint32_t sb = ts_node_start_byte(match->captures[i].node);
			uint32_t eb = ts_node_end_byte(match->captures[i].node);
			if (sb > eb || eb > source_len) {
				return 0;
			}
			*out_ptr = (const char *)(source + sb);
			*out_len = (size_t)(eb - sb);
			return 1;
		}
	}
	return 0;
}

static int
eval_match_predicates(const TSQuery *query, const TSQueryMatch *match,
                      const uint8_t *source, size_t source_len,
                      ts_progress_ctx *pctx)
{
	uint32_t step_count = 0;
	const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, match->pattern_index, &step_count);
	uint32_t i = 0;

	while (i < step_count) {
		uint32_t start = i;
		uint32_t end;
		const char *op;
		uint32_t op_len = 0;

		while (i < step_count && steps[i].type != TSQueryPredicateStepTypeDone) {
			i++;
		}
		end = i;
		if (i < step_count) i++; /* consume Done */

		if (end <= start || steps[start].type != TSQueryPredicateStepTypeString) {
			continue;
		}
		op = ts_query_string_value_for_id(query, steps[start].value_id, &op_len);
		if (!op) continue;

		/* #eq? / #not-eq? @cap ("str" | @cap2) */
		if ((op_len == 3 && memcmp(op, "eq?", 3) == 0) ||
		    (op_len == 7 && memcmp(op, "not-eq?", 7) == 0)) {
			int negate = (op_len == 7);
			if (end - start == 3 && steps[start + 1].type == TSQueryPredicateStepTypeCapture) {
				const char *a_ptr = NULL, *b_ptr = NULL;
				size_t a_len = 0, b_len = 0;
				int eq = 0;
				if (!capture_slice(match, steps[start + 1].value_id, source, source_len, &a_ptr, &a_len)) {
					if (!negate) return 0;
					continue;
				}
				if (steps[start + 2].type == TSQueryPredicateStepTypeString) {
					uint32_t bl = 0;
					b_ptr = ts_query_string_value_for_id(query, steps[start + 2].value_id, &bl);
					b_len = bl;
				} else if (steps[start + 2].type == TSQueryPredicateStepTypeCapture) {
					if (!capture_slice(match, steps[start + 2].value_id, source, source_len, &b_ptr, &b_len)) {
						if (!negate) return 0;
						continue;
					}
				} else {
					continue;
				}
				eq = (a_len == b_len && (a_len == 0 || memcmp(a_ptr, b_ptr, a_len) == 0));
				if (negate ? eq : !eq) return 0;
			}
		} else if ((op_len == 7 && memcmp(op, "any-of?", 7) == 0) ||
		           (op_len == 11 && memcmp(op, "not-any-of?", 11) == 0)) {
			int negate = (op_len == 11);
			if (end - start >= 3 && steps[start + 1].type == TSQueryPredicateStepTypeCapture) {
				const char *a_ptr = NULL;
				size_t a_len = 0;
				int found = 0;
				uint32_t k;
				if (!capture_slice(match, steps[start + 1].value_id, source, source_len, &a_ptr, &a_len)) {
					if (!negate) return 0;
					continue;
				}
				for (k = start + 2; k < end; k++) {
					if (steps[k].type == TSQueryPredicateStepTypeString) {
						uint32_t bl = 0;
						const char *b_ptr = ts_query_string_value_for_id(query, steps[k].value_id, &bl);
						if ((size_t)bl == a_len && (a_len == 0 || memcmp(a_ptr, b_ptr, a_len) == 0)) {
							found = 1;
							break;
						}
					}
				}
				if (negate ? found : !found) return 0;
			}
		} else if ((op_len == 6 && memcmp(op, "match?", 6) == 0) ||
		           (op_len == 10 && memcmp(op, "not-match?", 10) == 0)) {
			int negate = (op_len == 10);
			if (end - start == 3 &&
			    steps[start + 1].type == TSQueryPredicateStepTypeCapture &&
			    steps[start + 2].type == TSQueryPredicateStepTypeString) {
				const char *a_ptr = NULL;
				size_t a_len = 0;
				uint32_t pat_len = 0;
				const char *pat = ts_query_string_value_for_id(query, steps[start + 2].value_id, &pat_len);
				int m;
				if (!capture_slice(match, steps[start + 1].value_id, source, source_len, &a_ptr, &a_len)) {
					if (!negate) return 0;
					continue;
				}
				m = ts_regex_search_bounded(
					pat, pat_len, a_ptr, a_len,
					pctx ? &pctx->steps : NULL,
					pctx ? pctx->max_steps : 0,
					pctx ? pctx->start_us : 0,
					pctx ? pctx->timeout_us : 0);
				if (m == -2) {
					if (pctx) pctx->cancel_status = TS_STATUS_STEP_LIMIT;
					return 0;
				}
				if (m == -3) {
					if (pctx) pctx->cancel_status = TS_STATUS_TIMEOUT;
					return 0;
				}
				if (m == -1) {
					/* Invalid or unsupported regex pattern: fail closed */
					return 0;
				}
				if (m >= 0) {
					if (negate ? (m == 1) : (m == 0)) return 0;
				}
			}
		}
	}
	return 1;
}

TS_ENG_API int
ts_engine_query_exec(
	uint64_t query_handle, uint64_t tree_handle,
	const uint8_t *source, size_t source_len,
	uint32_t start_byte, uint32_t end_byte,
	uint32_t flags, uint32_t max_captures,
	ts_query_exec_result *out)
{
	ts_query_entry *qe;
	ts_tree_entry *te;
	jmp_buf oom_env;
	volatile uint64_t epoch = 0;
	TSQueryCursor * volatile cursor = NULL;
	TSQueryCursorOptions qopts;
	ts_progress_ctx pctx;
	TSQueryMatch match;
	uint32_t cap_idx = 0;
	uint32_t * volatile words = NULL;
	uint32_t cap = 64u;
	uint32_t count = 0;
	int eval_preds = ((flags & TS_QFLAG_NO_PREDICATES) == 0u) && (source != NULL);
	int status = TS_STATUS_OK;
	uint64_t budget;
	int have_cached_match = 0;
	uint32_t cached_match_id = 0;
	int cached_pred_ok = 1;
	int rc;

	memset(out, 0, sizeof(*out));
	rc = ts_table_get_query(query_handle, &qe);
	if (rc != 0) return rc;
	rc = ts_table_get_tree(tree_handle, &te);
	if (rc != 0) return rc;
	if (qe->lang_id != te->lang_id) {
		return TS_E_MISMATCH;
	}
	if (end_byte < start_byte) {
		return TS_E_BAD_ARG;
	}
	if (start_byte > 0u && start_byte == end_byte) {
		out->status = TS_STATUS_OK;
		return 0;
	}
	if (max_captures == 0 || max_captures > TS_DEFAULT_MAX_CAPTURES) {
		max_captures = TS_DEFAULT_MAX_CAPTURES;
	}
	budget = ts_track_get_budget();
	if (budget > 0 && ts_track_live_bytes() >= budget) {
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}

	words = (uint32_t *)malloc((size_t)cap * TS_CAPTURE_STRIDE * sizeof(uint32_t));
	if (!words) {
		return TS_E_NO_MEM;
	}

	if (setjmp(oom_env) != 0) {
		ts_track_epoch_abort(epoch);
		free(words);
		out->status = TS_STATUS_MEM_LIMIT;
		return 0;
	}
	epoch = ts_track_epoch_begin(&oom_env, budget);

	cursor = ts_query_cursor_new();
	if (!cursor) {
		ts_track_epoch_end();
		free(words);
		return TS_E_NO_MEM;
	}

	if (end_byte > start_byte) {
		ts_query_cursor_set_byte_range(cursor, start_byte, end_byte);
	}
	ts_query_cursor_set_match_limit(cursor, 65536u);

	pctx.start_us = ts_clock_now_us();
	pctx.timeout_us = g_timeout_micros;
	pctx.max_steps = g_max_steps;
	pctx.mem_budget = budget;
	pctx.steps = 0;
	pctx.cancel_status = TS_STATUS_OK;

	qopts.payload = &pctx;
	qopts.progress_callback = query_progress_cb;

	ts_query_cursor_exec_with_options(cursor, qe->query, ts_tree_root_node(te->tree), &qopts);

	while (ts_query_cursor_next_capture(cursor, &match, &cap_idx)) {
		TSQueryCapture c;
		TSPoint sp, ep;
		uint32_t *w;

		if (pctx.cancel_status != TS_STATUS_OK) {
			status = pctx.cancel_status;
			break;
		}
		if (eval_preds) {
			if (!have_cached_match || cached_match_id != match.id) {
				cached_match_id = match.id;
				cached_pred_ok = eval_match_predicates(qe->query, &match, source, source_len, &pctx);
				have_cached_match = 1;
			}
			if (pctx.cancel_status != TS_STATUS_OK) {
				status = pctx.cancel_status;
				break;
			}
			if (!cached_pred_ok) {
				continue;
			}
		}
		if (count >= max_captures) {
			status = TS_STATUS_CAPTURE_LIMIT;
			break;
		}
		if (count >= cap) {
			uint32_t new_cap = (cap > max_captures / 2u) ? max_captures : (cap * 2u);
			uint32_t *nw;
			if (new_cap <= cap) new_cap = max_captures;
			nw = (uint32_t *)realloc(words, (size_t)new_cap * TS_CAPTURE_STRIDE * sizeof(uint32_t));
			if (!nw) {
				ts_track_epoch_end();
				free(words);
				ts_query_cursor_delete(cursor);
				return TS_E_NO_MEM;
			}
			words = nw;
			cap = new_cap;
		}
		c = match.captures[cap_idx];
		sp = ts_node_start_point(c.node);
		ep = ts_node_end_point(c.node);
		w = words + ((size_t)count * TS_CAPTURE_STRIDE);
		w[0] = (uint32_t)match.pattern_index;
		w[1] = c.index;
		w[2] = (uint32_t)ts_node_symbol(c.node) | ((node_flags_of(c.node) & 0xFFFFu) << 16);
		w[3] = match.id;
		w[4] = ts_node_start_byte(c.node);
		w[5] = ts_node_end_byte(c.node);
		w[6] = sp.row;
		w[7] = sp.column;
		w[8] = ep.row;
		w[9] = ep.column;
		count++;
	}

	ts_track_epoch_end();
	if (status == TS_STATUS_OK && pctx.cancel_status != TS_STATUS_OK) {
		status = pctx.cancel_status;
	}
	out->did_exceed_match_limit = ts_query_cursor_did_exceed_match_limit(cursor) ? 1 : 0;
	ts_query_cursor_delete(cursor);

	out->status = status;
	if (status != TS_STATUS_OK) {
		free(words);
		out->capture_count = 0;
		out->words = NULL;
		out->word_count = 0;
		return 0;
	}
	out->capture_count = count;
	out->words = words;
	out->word_count = (size_t)count * TS_CAPTURE_STRIDE;
	return 0;
}

TS_ENG_API int
ts_engine_query_free(uint64_t query_handle)
{
	return ts_table_free_query(query_handle);
}
