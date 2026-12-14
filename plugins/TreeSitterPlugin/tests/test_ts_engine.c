/* test_ts_engine.c -- comprehensive C unit & adversarial test suite for TreeSitterPlugin.
 * Compiled under -Wall -Wextra -Werror and ASan/UBSan by tests/run-c-tests.sh. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tsEngine.h"

/* Internal regex test hook */
extern int ts_regex_search(const char *pat, size_t pat_len, const char *text, size_t text_len);

static int g_checks = 0;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static void
verify_tape_invariants(const ts_tape_result *res, uint32_t max_byte)
{
	uint32_t i;
	CHECK(res->status == TS_STATUS_OK);
	CHECK(res->word_count == (size_t)res->node_count * TS_TAPE_STRIDE);
	for (i = 0; i < res->node_count; i++) {
		const uint32_t *w = res->words + ((size_t)i * TS_TAPE_STRIDE);
		uint32_t sb = w[2], eb = w[3];
		uint32_t sr = w[4], sc = w[5], er = w[6], ec = w[7];
		uint32_t parent = w[8], sub_end = w[9];

		CHECK(sb <= eb);
		CHECK(eb <= max_byte);
		CHECK(sr < er || (sr == er && sc <= ec));
		if (i == 0) {
			CHECK(parent == TS_TAPE_NO_PARENT);
		} else {
			CHECK(parent < i);
			/* Child must fall within parent's subtreeEndIdx */
			CHECK(sub_end <= res->words[(size_t)parent * TS_TAPE_STRIDE + 9u]);
		}
		CHECK(sub_end >= i);
		CHECK(sub_end < res->node_count);
	}
}

static void
test_metadata_and_languages(void)
{
	uint32_t n = ts_engine_language_count();
	uint32_t i;

	CHECK(ts_engine_abi_version() == 15u);
	CHECK(ts_engine_min_abi_version() <= 14u);
	CHECK(n == 16u);

	for (i = 0; i < n; i++) {
		const char *name = ts_engine_language_name(i);
		ts_lang_info info;
		char *syms = NULL, *flds = NULL;
		uint8_t *flgs = NULL;
		size_t syms_len = 0, flgs_len = 0, flds_len = 0;
		ts_query_compile_result qres;

		CHECK(name != NULL && strlen(name) > 0);
		CHECK(ts_engine_language_info(name, strlen(name), &info,
			&syms, &syms_len, &flgs, &flgs_len, &flds, &flds_len) == 0);
		CHECK(info.abi_version >= ts_engine_min_abi_version());
		CHECK(info.abi_version <= ts_engine_abi_version());
		CHECK(info.symbol_count > 5u);
		CHECK(syms_len > info.symbol_count);
		CHECK(flgs_len == info.symbol_count);
		CHECK(flds_len >= 1u);
		CHECK(info.highlights_query != NULL && info.highlights_query_len > 20u);

		/* Every bundled upstream highlights.scm MUST compile cleanly! */
		CHECK(ts_engine_query_compile(name, strlen(name),
			(const uint8_t *)info.highlights_query, info.highlights_query_len, &qres) == 0);
		CHECK(qres.status == TS_STATUS_OK);
		CHECK(qres.query_handle >= (1ULL << 56));
		CHECK(qres.pattern_count > 0u);
		CHECK(qres.capture_count > 0u);
		ts_engine_free_buf(qres.capture_names_nul);
		CHECK(ts_engine_query_free(qres.query_handle) == 0);

		ts_engine_free_buf(syms);
		ts_engine_free_buf(flgs);
		ts_engine_free_buf(flds);
	}

	/* Unknown language */
	{
		ts_lang_info info;
		char *a = NULL, *b = NULL;
		uint8_t *c = NULL;
		size_t al = 0, bl = 0, cl = 0;
		CHECK(ts_engine_language_info("nosuchlang", 10, &info, &a, &al, &c, &cl, &b, &bl) == TS_E_NOT_FOUND);
	}
}

static void
test_oneshot_all_languages(void)
{
	struct {
		const char *lang;
		const char *src;
		int expect_error;
	} cases[] = {
		{ "json", "{\"k\": [1, true, null, \"héllo\"]}", 0 },
		{ "json", "{\"broken\": [1, 2,}", 1 },
		{ "c", "#define MAX_N 42\nint add(int a, int b) { return a + b; }\n", 0 },
		{ "javascript", "class Greeter { say(x) { return `hi ${x}`; } }\nconst PI = 3.14;\n", 0 },
		{ "python", "def fib(n):\n    if n <= 1:\n        return n\n    return fib(n-1) + fib(n-2)\n", 0 },
		{ "smalltalk", "add: a to: b\n\t| sum |\n\tsum := a + b.\n\t^ sum\n", 0 },
		{ "smalltalk", "Class { #name : #Point }\nPoint >> x [ ^ x ]\n", 0 },
		{ "smalltalk", "| x |\nx := 16rFF + -1.\nx printString\n", 0 },
		{ "html", "<!DOCTYPE html><html><body><div class=\"hi\">Hello</div></body></html>", 0 },
		{ "css", ":root { --accent: #ff0; } .btn:hover { color: var(--accent); }", 0 },
		{ "rust", "const MAX: usize = 10;\nfn add(a: i32, b: i32) -> i32 { a + b }\n", 0 },
		{ "sql", "SELECT id, name FROM users WHERE active = TRUE ORDER BY id DESC;", 0 },
		{ "toml", "[package]\nname = \"pharo\"\nversion = \"12.0\"\nenabled = true\n", 0 },
		{ "yaml", "name: pharo\nversions:\n  - 14\n  - 15\n", 0 },
		{ "bash", "#!/bin/sh\nfor x in 1 2 3; do echo \"$x\"; done\n", 0 },
		{ "markdown", "# Heading\n\nParagraph with **bold** and `code`.\n\n- item 1\n- item 2\n", 0 },
		{ "markdown_inline", "Hello *world* and **bold** and `code` [link](https://pharo.org)", 0 },
		{ "typescript", "interface User { id: number; name: string; }\nconst greet = (u: User): string => u.name;\n", 0 },
		{ "tsx", "export const App = ({ name }: { name: string }) => <div className=\"a\">{name}</div>;\n", 0 },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		ts_tape_result all_res, named_res;
		size_t slen = strlen(cases[i].src);

		CHECK(ts_engine_parse_oneshot(cases[i].lang, strlen(cases[i].lang),
			(const uint8_t *)cases[i].src, slen, 0u, 0u, 0u, &all_res) == 0);
		verify_tape_invariants(&all_res, (uint32_t)slen);
		CHECK(all_res.node_count > 3u);
		CHECK(all_res.has_error == cases[i].expect_error);

		CHECK(ts_engine_parse_oneshot(cases[i].lang, strlen(cases[i].lang),
			(const uint8_t *)cases[i].src, slen, TS_TFLAG_NAMED_ONLY, 0u, 0u, &named_res) == 0);
		verify_tape_invariants(&named_res, (uint32_t)slen);
		CHECK(named_res.node_count <= all_res.node_count);
		CHECK(named_res.node_count > 1u);

		ts_engine_free_buf(all_res.words);
		ts_engine_free_buf(named_res.words);
	}

	/* Node limit and depth limit */
	{
		const char *json = "[1, 2, 3, 4, 5, 6, 7, 8]";
		ts_tape_result res;
		CHECK(ts_engine_parse_oneshot("json", 4, (const uint8_t *)json, strlen(json), 0u, 3u, 0u, &res) == 0);
		CHECK(res.status == TS_STATUS_NODE_LIMIT);
		CHECK(res.words == NULL);

		const char *deep = "[[[[[[1]]]]]]";
		CHECK(ts_engine_parse_oneshot("json", 4, (const uint8_t *)deep, strlen(deep), 0u, 0u, 3u, &res) == 0);
		CHECK(res.status == TS_STATUS_DEPTH_LIMIT);
		CHECK(res.words == NULL);
	}
}

static void
test_incremental_edit_and_ranges(void)
{
	uint64_t ph = 0;
	ts_parse_result p1, p2;
	ts_edit_spec edit;
	ts_ranges_result rr;
	ts_sexp_result s1, s2;
	ts_tape_result tr;
	const char *src1 = "int main(void) { int x = 1; return x; }\n";
	const char *src2 = "int main(void) { int x = 9999; return x; }\n";
	int found = 0;
	uint32_t rec[TS_TAPE_STRIDE];

	CHECK(ts_engine_parser_new("c", 1, &ph) == 0);
	CHECK(ph >= (1ULL << 56));

	CHECK(ts_engine_parser_parse(ph, 0, (const uint8_t *)src1, strlen(src1), &p1) == 0);
	CHECK(p1.status == TS_STATUS_OK && !p1.has_error);
	CHECK(p1.tree_handle >= (1ULL << 56));

	/* Invalid edit invariants must fail cleanly */
	memset(&edit, 0, sizeof(edit));
	edit.start_byte = 10;
	edit.old_end_byte = 5;
	CHECK(ts_engine_tree_edit(p1.tree_handle, &edit) == TS_E_BAD_EDIT);

	/* Replace "1" at byte 25..26 with "9999" (25..29) */
	memset(&edit, 0, sizeof(edit));
	edit.start_byte = 25;
	edit.old_end_byte = 26;
	edit.new_end_byte = 29;
	edit.start_row = 0;   edit.start_col = 25;
	edit.old_end_row = 0; edit.old_end_col = 26;
	edit.new_end_row = 0; edit.new_end_col = 29;
	CHECK(ts_engine_tree_edit(p1.tree_handle, &edit) == 0);

	CHECK(ts_engine_parser_parse(ph, p1.tree_handle, (const uint8_t *)src2, strlen(src2), &p2) == 0);
	CHECK(p2.status == TS_STATUS_OK && !p2.has_error);

	/* Changed ranges */
	CHECK(ts_engine_tree_changed_ranges(p1.tree_handle, p2.tree_handle, 0u, &rr) == 0);
	CHECK(rr.status == TS_STATUS_OK);
	/* Even if the literal node shape is unchanged or changed, call succeeds cleanly */
	ts_engine_free_buf(rr.words);

	/* S-expression & nodeAt */
	CHECK(ts_engine_tree_sexp(p2.tree_handle, 0u, &s2) == 0);
	CHECK(s2.status == TS_STATUS_OK && strstr(s2.bytes, "translation_unit") != NULL);
	CHECK(strstr(s2.bytes, "number_literal") != NULL);
	ts_engine_free_buf(s2.bytes);

	/* S-exp maxBytes guard */
	CHECK(ts_engine_tree_sexp(p2.tree_handle, 8u, &s1) == 0);
	CHECK(s1.status == TS_STATUS_OUTPUT_TOO_LARGE && s1.bytes == NULL);

	/* nodeAt on "9999" (bytes 25..29) */
	CHECK(ts_engine_tree_node_at(p2.tree_handle, 25, 29, 1, &found, rec) == 0);
	CHECK(found == 1);
	CHECK(rec[2] == 25u && rec[3] == 29u);

	/* Sub-range tape extraction & empty non-zero range [20, 20) -> 0 nodes */
	CHECK(ts_engine_tree_tape(p2.tree_handle, TS_TFLAG_NAMED_ONLY, 20u, 30u, 0u, 0u, &tr) == 0);
	verify_tape_invariants(&tr, (uint32_t)strlen(src2));
	CHECK(tr.node_count > 0u);
	ts_engine_free_buf(tr.words);

	CHECK(ts_engine_tree_tape(p2.tree_handle, 0u, 20u, 20u, 0u, 0u, &tr) == 0);
	CHECK(tr.status == TS_STATUS_OK && tr.node_count == 0u && tr.words == NULL);
	CHECK(ts_engine_tree_tape(p2.tree_handle, 0u, 30u, 20u, 0u, 0u, &tr) == TS_E_BAD_ARG);

	/* Cross-language mismatch checks */
	{
		uint64_t jph = 0;
		ts_parse_result jp;
		CHECK(ts_engine_parser_new("json", 4, &jph) == 0);
		CHECK(ts_engine_parser_parse(jph, p2.tree_handle, (const uint8_t *)"{}", 2, &jp) == TS_E_MISMATCH);
		CHECK(ts_engine_parser_parse(jph, 0, (const uint8_t *)"{}", 2, &jp) == 0);
		CHECK(ts_engine_tree_changed_ranges(p2.tree_handle, jp.tree_handle, 0u, &rr) == TS_E_MISMATCH);
		CHECK(ts_engine_tree_free(jp.tree_handle) == 0);
		CHECK(ts_engine_parser_free(jph) == 0);
	}

	CHECK(ts_engine_tree_free(p1.tree_handle) == 0);
	CHECK(ts_engine_tree_free(p2.tree_handle) == 0);
	CHECK(ts_engine_parser_free(ph) == 0);
}

static void
test_queries_and_predicates(void)
{
	uint64_t ph = 0;
	ts_parse_result pr;
	ts_query_compile_result qc;
	ts_query_exec_result qe;
	const char *py =
		"MAX_VAL = 100\n"
		"class Widget:\n"
		"    pass\n"
		"def f(x):\n"
		"    return len(x) + MAX_VAL\n";
	const char *pat =
		"((identifier) @const (#match? @const \"^[A-Z][A-Z_]*$\"))\n"
		"((identifier) @builtin (#any-of? @builtin \"len\" \"print\"))\n"
		"((identifier) @cls (#eq? @cls \"Widget\"))\n";

	CHECK(ts_engine_parser_new("python", 6, &ph) == 0);
	CHECK(ts_engine_parser_parse(ph, 0, (const uint8_t *)py, strlen(py), &pr) == 0);
	CHECK(pr.status == TS_STATUS_OK && !pr.has_error);

	CHECK(ts_engine_query_compile("python", 6, (const uint8_t *)pat, strlen(pat), &qc) == 0);
	CHECK(qc.status == TS_STATUS_OK && qc.pattern_count == 3u && qc.capture_count == 3u);
	ts_engine_free_buf(qc.capture_names_nul);

	CHECK(ts_engine_query_exec(qc.query_handle, pr.tree_handle,
		(const uint8_t *)py, strlen(py), 0u, 0u, 0u, 0u, &qe) == 0);
	CHECK(qe.status == TS_STATUS_OK);
	/* MAX_VAL (2 occurrences) + Widget (1) + len (1) = 4 captures */
	CHECK(qe.capture_count == 4u);
	ts_engine_free_buf(qe.words);

	/* Without predicate evaluation, every identifier matches all 3 patterns */
	CHECK(ts_engine_query_exec(qc.query_handle, pr.tree_handle,
		(const uint8_t *)py, strlen(py), 0u, 0u, TS_QFLAG_NO_PREDICATES, 0u, &qe) == 0);
	CHECK(qe.status == TS_STATUS_OK);
	CHECK(qe.capture_count > 10u);
	ts_engine_free_buf(qe.words);

	/* Capture limit */
	CHECK(ts_engine_query_exec(qc.query_handle, pr.tree_handle,
		(const uint8_t *)py, strlen(py), 0u, 0u, 0u, 2u, &qe) == 0);
	CHECK(qe.status == TS_STATUS_CAPTURE_LIMIT && qe.words == NULL);

	/* Run official Python highlights.scm on the sample! */
	{
		ts_lang_info info;
		char *a = NULL, *b = NULL;
		uint8_t *c = NULL;
		size_t al = 0, bl = 0, cl = 0;
		ts_query_compile_result hq;
		ts_query_exec_result he;

		CHECK(ts_engine_language_info("python", 6, &info, &a, &al, &c, &cl, &b, &bl) == 0);
		CHECK(ts_engine_query_compile("python", 6,
			(const uint8_t *)info.highlights_query, info.highlights_query_len, &hq) == 0);
		CHECK(hq.status == TS_STATUS_OK);
		CHECK(ts_engine_query_exec(hq.query_handle, pr.tree_handle,
			(const uint8_t *)py, strlen(py), 0u, 0u, 0u, 0u, &he) == 0);
		CHECK(he.status == TS_STATUS_OK && he.capture_count >= 10u);
		ts_engine_free_buf(he.words);
		ts_engine_free_buf(hq.capture_names_nul);
		CHECK(ts_engine_query_free(hq.query_handle) == 0);
		ts_engine_free_buf(a);
		ts_engine_free_buf(b);
		ts_engine_free_buf(c);
	}

	/* Syntax error query reports exact status & offset */
	{
		const char *bad = "(nonexistent_node_xyz) @x";
		ts_query_compile_result bq;
		CHECK(ts_engine_query_compile("python", 6, (const uint8_t *)bad, strlen(bad), &bq) == 0);
		CHECK(bq.status == TS_STATUS_QUERY_NODE_TYPE);
		CHECK(bq.query_handle == 0u);
		CHECK(bq.error_offset == 1u);
	}

	CHECK(ts_engine_query_free(qc.query_handle) == 0);
	CHECK(ts_engine_tree_free(pr.tree_handle) == 0);
	CHECK(ts_engine_parser_free(ph) == 0);
}

static void
test_regex_redos_safety(void)
{
	char evil[128];
	memset(evil, 'a', 100);
	evil[100] = '\0';
	/* Classic backtracking ReDoS pattern completes in microseconds in Thompson NFA */
	CHECK(ts_regex_search("(a+)+b", 6, evil, 100) == 0);
	CHECK(ts_regex_search("^[A-Z][A-Z\\d_]*$", 16, "FOO_BAR_2", 9) == 1);
	CHECK(ts_regex_search("^[A-Z][A-Z\\d_]*$", 16, "foo_bar", 7) == 0);
	CHECK(ts_regex_search("^(abs|len|print)$", 17, "len", 3) == 1);
	CHECK(ts_regex_search("^(abs|len|print)$", 17, "length", 6) == 0);
	CHECK(ts_regex_search("[invalid", 8, "x", 1) == -1);
	CHECK(ts_regex_search("\\bfoo\\b", 7, "bfoob", 5) == -1);
}

static void
test_handles_limits_and_adversarial(void)
{
	ts_stats st;
	uint64_t ph = 0;
	ts_parse_result pr;
	uint64_t handles[TS_MAX_PARSERS];
	uint32_t i;

	/* Forged / cross-kind handles */
	CHECK(ts_engine_parser_free(0) == TS_E_NOT_FOUND);
	CHECK(ts_engine_parser_free(12345) == TS_E_NOT_FOUND);
	CHECK(ts_engine_parser_free((1ULL << 56) | 1ULL) == TS_E_NOT_FOUND);

	CHECK(ts_engine_parser_new("json", 4, &ph) == 0);
	CHECK(ts_engine_tree_free(ph) == TS_E_NOT_FOUND);  /* wrong kind */
	CHECK(ts_engine_query_free(ph) == TS_E_NOT_FOUND); /* wrong kind */
	CHECK(ts_engine_parser_free(ph) == 0);
	CHECK(ts_engine_parser_free(ph) == TS_E_NOT_FOUND); /* double free */

	/* Table exhaustion (64 parsers) */
	for (i = 0; i < TS_MAX_PARSERS; i++) {
		CHECK(ts_engine_parser_new("json", 4, &handles[i]) == 0);
	}
	CHECK(ts_engine_parser_new("json", 4, &ph) == TS_E_LIMIT);
	CHECK(ts_engine_parser_free(handles[0]) == 0);
	CHECK(ts_engine_parser_new("json", 4, &handles[0]) == 0);
	ts_engine_free_all();

	/* Adversarial inputs: empty, NUL bytes, invalid UTF-8, deep nesting */
	{
		const uint8_t nul_src[] = { '{', 0, '"', 'a', '"', ':', 0, '1', '}' };
		const uint8_t bad_utf8[] = { 0xFF, 0xFE, 0x80, 0xC0, '{', '}' };
		char deep[402];
		ts_tape_result tr;

		CHECK(ts_engine_parse_oneshot("json", 4, (const uint8_t *)"", 0, 0u, 0u, 0u, &tr) == 0);
		CHECK(tr.status == TS_STATUS_OK);
		ts_engine_free_buf(tr.words);

		CHECK(ts_engine_parse_oneshot("json", 4, nul_src, sizeof(nul_src), 0u, 0u, 0u, &tr) == 0);
		CHECK(tr.status == TS_STATUS_OK);
		ts_engine_free_buf(tr.words);

		CHECK(ts_engine_parse_oneshot("c", 1, bad_utf8, sizeof(bad_utf8), 0u, 0u, 0u, &tr) == 0);
		CHECK(tr.status == TS_STATUS_OK);
		ts_engine_free_buf(tr.words);

		memset(deep, '[', 200);
		deep[200] = '1';
		memset(deep + 201, ']', 200);
		deep[401] = '\0';
		CHECK(ts_engine_parse_oneshot("json", 4, (const uint8_t *)deep, 401, 0u, 0u, 0u, &tr) == 0);
		verify_tape_invariants(&tr, 401u);
		CHECK(!tr.has_error);
		ts_engine_free_buf(tr.words);
	}

	/* Cooperative step limit + parser recovery */
	{
		char big_json[4096];
		size_t pos = 0;
		big_json[pos++] = '[';
		while (pos + 4 < sizeof(big_json)) {
			big_json[pos++] = '1';
			big_json[pos++] = ',';
		}
		big_json[pos - 1] = ']';

		CHECK(ts_engine_set_budgets(TS_DEFAULT_MEM_BUDGET_BYTES, TS_DEFAULT_TIMEOUT_MICROS, 1u) == 0);
		CHECK(ts_engine_parser_new("json", 4, &ph) == 0);
		CHECK(ts_engine_parser_parse(ph, 0, (const uint8_t *)big_json, pos, &pr) == 0);
		CHECK(pr.status == TS_STATUS_STEP_LIMIT);
		CHECK(pr.tree_handle == 0u);

		/* Restore budgets and confirm parser is still healthy! */
		CHECK(ts_engine_set_budgets(0, 0, 0) == 0);
		CHECK(ts_engine_parser_parse(ph, 0, (const uint8_t *)"[1, 2]", 6, &pr) == 0);
		CHECK(pr.status == TS_STATUS_OK && !pr.has_error);
		CHECK(ts_engine_tree_free(pr.tree_handle) == 0);
		CHECK(ts_engine_parser_free(ph) == 0);
	}

	/* Memory budget enforcement (must not abort and must not leak!) */
	{
		ts_tape_result tr;
		CHECK(ts_engine_set_budgets(512u, TS_DEFAULT_TIMEOUT_MICROS, TS_DEFAULT_MAX_STEPS) == 0);
		CHECK(ts_engine_parse_oneshot("json", 4, (const uint8_t *)"[1,2,3,4,5,6,7,8]", 17, 0u, 0u, 0u, &tr) == 0);
		CHECK(tr.status == TS_STATUS_MEM_LIMIT);
		CHECK(ts_engine_set_budgets(0, 0, 0) == 0);
	}

	/* Verify ZERO leaked live bytes and balanced alloc/free counts after all frees */
	ts_engine_free_all();
	ts_engine_get_stats(&st);
	CHECK(st.live_parsers == 0u);
	CHECK(st.live_trees == 0u);
	CHECK(st.live_queries == 0u);
	CHECK(st.live_bytes == 0u);
	CHECK(st.alloc_count > 0u);
	CHECK(st.alloc_count == st.free_count);
	CHECK(st.peak_bytes > 0u);

	/* Session re-init invalidates previous session handles */
	CHECK(ts_engine_parser_new("json", 4, &ph) == 0);
	ts_engine_init(0xDEADBEEF12345678ULL);
	CHECK(ts_engine_parser_free(ph) == TS_E_NOT_FOUND);
	ts_engine_shutdown();
	ts_engine_get_stats(&st);
	CHECK(st.live_bytes == 0u);
}

int
main(void)
{
	ts_engine_init(0xCAFEBABE12345678ULL);
	test_metadata_and_languages();
	test_oneshot_all_languages();
	test_incremental_edit_and_ranges();
	test_queries_and_predicates();
	test_regex_redos_safety();
	test_handles_limits_and_adversarial();
	printf("test_ts_engine: ALL %d CHECKS PASSED\n", g_checks);
	return 0;
}
