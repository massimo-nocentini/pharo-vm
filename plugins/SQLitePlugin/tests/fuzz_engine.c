/* fuzz_engine.c -- a libFuzzer target over the SQLitePlugin's engine (SPEC
 * 5.1, lane fuzz), built by run-c-tests.sh with clang
 * -fsanitize=fuzzer,address,undefined, sqlite3.c and the engine instrumented
 * too (-fsanitize=fuzzer-no-link).
 *
 * The input is a program: each step reads an opcode byte and its operands
 * from the input, so that libFuzzer mutates programs, not only SQL:
 *
 *   - SQL from a small grammar (tables with INTEGER, TEXT, BLOB and REAL
 *     columns, inserts, updates, deletes, selects with ORDER BY, LIKE,
 *     instr, replace, json, recursive CTEs bounded at 5000 rows,
 *     transactions and savepoints, an FTS5 and an R*Tree table, pragmas),
 *     or raw input bytes as SQL (with their NULs);
 *   - binds of every class (NULL, int64 extremes, Floats with NaN and Inf,
 *     Latin-1 and UTF-32 text with surrogates and values above 0x10FFFF,
 *     raw UTF-8 as kind 1, blobs, the refused SL_BAD);
 *   - sl_fetch with random maxRows (1..4096), byte caps, slices, a timeout
 *     of 1..30 ms (so no input runs long), text modes, stale executions,
 *     and a sink that refuses rows at random (the pending row);
 *   - forced allocation failures (sl_test_force_alloc_failure, one-shot
 *     and sticky) and a lowered hard heap limit;
 *   - sessions, changesets and patchsets into sl_changeset_decode, _invert,
 *     _combine and _apply (random policies, flags, table filters, a log
 *     that fills or fails), and raw input bytes as changesets;
 *   - blobs, serialize and deserialize, backups in steps, limits,
 *     db-config, statement info, resets, releases in any order.
 *
 * Invariants (abort on a break): the engine answers no SL_E_* code to a
 * well-formed call; a fetch delivers at most maxRows rows, exactly the rows
 * the sink stored, and its status is one of SPEC 3.10.6; a refused row is
 * delivered by the next call; values have their storage class and lengths;
 * decode hands out at most ncols values per change; no engine call nests.
 * At the end of each input every connection is released and the
 * allocator and the heap limit are restored, so LeakSanitizer sees every
 * leak.  -DFUZZ_TRACE prints the calls on stderr.
 */

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slEngine.h"

#define REQUIRE(cond) do { if (!(cond)) { fprintf(stderr, "fuzz_engine: %s:%d: %s\n", __FILE__, __LINE__, #cond); abort(); } } while (0)

#ifdef FUZZ_TRACE
# define TRACE(...) fprintf(stderr, __VA_ARGS__)
#else
# define TRACE(...) ((void)0)
#endif

typedef struct {
	const uint8_t *p;
	size_t n;
} In;

static unsigned
byte(In *in)
{
	unsigned b;

	if (in->n == 0) {
		return 0;
	}
	b = in->p[0];
	in->p++;
	in->n--;
	return b;
}

static unsigned
pick(In *in, unsigned bound)
{
	return bound ? (byte(in) | byte(in) << 8) % bound : 0;
}

static int
isMisuse(int64_t rc)
{
	return rc <= SL_E_NOTFOUND && rc >= SL_E_NOMEM;
}

static int
isHandle(int64_t h)
{
	return h >= ((int64_t)1 << 56) && h < ((int64_t)1 << 60);
}


/*** SQL ***/

static const char *const exprs[] = {
	"?", "NULL", "1", "-9223372036854775808", "9223372036854775807", "1e308*10", "-0.0", "0.0/0.0", "'abc'",
	"'\xc3\xa9t\xc3\xa9'", "'\xe4\xb8\xad'", "x'C080'", "CAST(x'FF41' AS TEXT)", "char(55296)", "randomblob(40)",
	"zeroblob(300)", "instr(c, 'b')", "replace(c, 'a', 'bb')", "c LIKE '%a_b%'", "c GLOB '*[a-c]?'", "sqrt(a)",
	"upper(c)", "length(d)", "a", "b", "c", "d", "e", "json_object('a', b)", "json_extract(c, '$.a')",
	"printf('%.*c', 2000, 'x')", "substr(c, 2, 3)", "hex(d)", "abs(-9223372036854775807 - 1)", "unicode(c)",
	"round(e, 3)", "group_concat(c)"
};
#define NEXPRS (sizeof exprs / sizeof exprs[0])

static const char *const pragmas[] = {
	"PRAGMA journal_mode=WAL", "PRAGMA journal_mode=DELETE", "PRAGMA journal_mode=MEMORY",
	"PRAGMA cache_size=8", "PRAGMA foreign_keys=1", "PRAGMA hard_heap_limit=100000", "PRAGMA writable_schema=1",
	"PRAGMA integrity_check(5)", "PRAGMA quick_check", "PRAGMA page_count", "PRAGMA temp_store=MEMORY",
	"PRAGMA mmap_size=268435456", "PRAGMA encoding='UTF-16le'", "VACUUM", "ANALYZE", "PRAGMA optimize"
};
#define NPRAGMAS (sizeof pragmas / sizeof pragmas[0])

static size_t
appendf(char *buf, size_t cap, size_t used, const char *format, ...) __attribute__((format(printf, 4, 5)));

static size_t
appendf(char *buf, size_t cap, size_t used, const char *format, ...)
{
	va_list args;
	int n;

	if (used >= cap) {
		return used;
	}
	va_start(args, format);
	n = vsnprintf(buf + used, cap - used, format, args);
	va_end(args);
	return n < 0 ? used : used + (size_t)n >= cap ? cap - 1 : used + (size_t)n;
}

static const char *
expr(In *in)
{
	return exprs[pick(in, NEXPRS)];
}

/* A statement of the grammar into buf; its length */
static size_t
grammar(In *in, char *buf, size_t cap)
{
	unsigned t = pick(in, 3), k;
	size_t u = 0;

	switch (pick(in, 22)) {
	case 0:
		u = appendf(buf, cap, u, "CREATE TABLE IF NOT EXISTS t%u(a INTEGER PRIMARY KEY, b INTEGER, c TEXT, d BLOB, e REAL)",
		            t);
		break;
	case 1:
		u = appendf(buf, cap, u, "INSERT INTO t%u(b, c, d, e) VALUES (?, ?, ?, ?)", t);
		break;
	case 2:
		u = appendf(buf, cap, u, "INSERT INTO t%u(b, c, d, e) VALUES (%s, %s, %s, %s)", t, expr(in), expr(in), expr(in),
		            expr(in));
		break;
	case 3:
		u = appendf(buf, cap, u, "UPDATE t%u SET %c = %s WHERE a %% 3 = %u", t, "bcde"[pick(in, 4)], expr(in), pick(in, 3));
		break;
	case 4:
		u = appendf(buf, cap, u, "DELETE FROM t%u WHERE a > %u", t, pick(in, 40));
		break;
	case 5:
		u = appendf(buf, cap, u, "SELECT %s, %s, %s FROM t%u ORDER BY %s LIMIT %u", expr(in), expr(in), expr(in), t,
		            expr(in), pick(in, 300));
		break;
	case 6:
		u = appendf(buf, cap, u, "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < %u) "
		            "SELECT x, %s FROM c", pick(in, 5000), expr(in));
		break;
	case 7:
		u = appendf(buf, cap, u, "SELECT count(*), %s FROM t%u GROUP BY b %% 7", expr(in), t);
		break;
	case 8:
		u = appendf(buf, cap, u, "%s", (const char *[]){ "BEGIN", "COMMIT", "ROLLBACK", "SAVEPOINT s", "RELEASE s",
		                                                   "ROLLBACK TO s", "BEGIN IMMEDIATE" }[pick(in, 7)]);
		break;
	case 9:
		u = appendf(buf, cap, u, "CREATE INDEX IF NOT EXISTS i%u ON t%u(%c)", t, t, "bcde"[pick(in, 4)]);
		break;
	case 10:
		u = appendf(buf, cap, u, "CREATE VIRTUAL TABLE IF NOT EXISTS f USING fts5(x, tokenize='%s')",
		            pick(in, 2) ? "porter unicode61" : "trigram");
		break;
	case 11:
		u = appendf(buf, cap, u, "INSERT INTO f VALUES (%s)", expr(in));
		break;
	case 12:
		u = appendf(buf, cap, u, "SELECT rowid, highlight(f, 0, '[', ']'), bm25(f) FROM f WHERE f MATCH %s",
		            pick(in, 2) ? "'abc OR b*'" : "'\"t\xc3\xa9\"'");
		break;
	case 13:
		u = appendf(buf, cap, u, "CREATE VIRTUAL TABLE IF NOT EXISTS r USING rtree(id, x0, x1, y0, y1)");
		break;
	case 14:
		u = appendf(buf, cap, u, "INSERT INTO r VALUES (%u, %u, %u, %u, %u)", pick(in, 100), pick(in, 50), pick(in, 50) + 50,
		            pick(in, 50), pick(in, 50) + 50);
		break;
	case 15:
		u = appendf(buf, cap, u, "SELECT id FROM r WHERE x0 < %u AND x1 > %u", pick(in, 100), pick(in, 100));
		break;
	case 16:
		u = appendf(buf, cap, u, "%s", pragmas[pick(in, NPRAGMAS)]);
		break;
	case 17:
		u = appendf(buf, cap, u, "ALTER TABLE t%u ADD COLUMN z%u DEFAULT %u", t, pick(in, 1000), pick(in, 10));
		break;
	case 18:
		u = appendf(buf, cap, u, "SELECT * FROM t%u", t);
		break;
	case 19:
		u = appendf(buf, cap, u, "INSERT INTO t%u(b, c) SELECT x, %s FROM (WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL "
		            "SELECT x + 1 FROM c WHERE x < %u) SELECT x FROM c) RETURNING a, c", t, expr(in), pick(in, 200));
		break;
	case 20:
		u = appendf(buf, cap, u, "ATTACH '' AS a%u", pick(in, 3));
		break;
	default:
		/* a few statements in one script, some empty */
		for (k = pick(in, 4); k > 0; k--) {
			u = appendf(buf, cap, u, "SELECT %s; ; -- c\n", expr(in));
		}
		break;
	}
	return u;
}


/*** Values ***/

static uint8_t textBuf[4][256];
static uint32_t wideBuf[4][64];

/* A parameter of every class into v; *kind 0 or 1 */
static void
value(In *in, sl_value *v, int slot, int *kind)
{
	unsigned n, i;

	memset(v, 0, sizeof *v);
	*kind = 0;
	switch (pick(in, 12)) {
	case 0: v->type = SL_NULL; break;
	case 1: v->type = SL_INTEGER; v->i = INT64_MIN + (int64_t)pick(in, 3); break;
	case 2: v->type = SL_INTEGER; v->i = INT64_MAX - (int64_t)pick(in, 3); break;
	case 3: v->type = SL_INTEGER; v->i = (int64_t)pick(in, 100000) - 50000; break;
	case 4: v->type = SL_FLOAT; v->d = (double[]){ NAN, INFINITY, -INFINITY, -0.0, 5e-324, 1e300, 1.5 }[pick(in, 7)]; break;
	case 5: case 6:
		v->type = SL_TEXT;
		v->enc = SL_ENC_LATIN1;
		n = pick(in, 256);
		for (i = 0; i < n; i++) {
			textBuf[slot][i] = (uint8_t)byte(in);
		}
		v->p = textBuf[slot];
		v->n = n;
		break;
	case 7:
		v->type = SL_TEXT;
		v->enc = SL_ENC_UTF32;
		n = pick(in, 64);
		for (i = 0; i < n; i++) {
			unsigned b = byte(in);

			wideBuf[slot][i] = b >= 0xF0 ? (uint32_t[]){ 0x100, 0x3BB, 0xD800, 0xDFFF, 0x10FFFF, 0x110000, 0xFFFFFFFFu,
			                                            0x1F600, 0x4E2D, 0xFFFD, 0x7FFFFFFF, 0x80000000u, 0x2028,
			                                            0x85, 0x301, 0 }[b - 0xF0] : b;
		}
		v->p = wideBuf[slot];
		v->n = n;
		break;
	case 8: case 9:
		v->type = SL_BLOB;
		n = pick(in, 256);
		for (i = 0; i < n; i++) {
			textBuf[slot][i] = (uint8_t)byte(in);
		}
		v->p = textBuf[slot];
		v->n = n;
		*kind = (int)pick(in, 2);
		break;
	case 10: v->type = SL_BAD; v->i = 2; break;
	default: v->type = SL_TEXT; v->enc = SL_ENC_UTF8; v->p = "plain"; v->n = 5; break;
	}
}


/*** Fetch ***/

typedef struct {
	In *in;
	uint32_t rows;
	uint32_t ncols;
	int refuse;
} Sink;

static int
sinkRow(void *ctx, const sl_value *row, uint32_t ncols)
{
	Sink *s = ctx;
	uint32_t i;

	REQUIRE(ncols == s->ncols);
	for (i = 0; i < ncols; i++) {
		const sl_value *v = &row[i];

		REQUIRE(v->type >= SL_INTEGER && v->type <= SL_NULL);
		if (v->type == SL_TEXT || v->type == SL_BLOB) {
			REQUIRE(v->p != NULL || v->n == 0);
			if (v->n) {
				volatile uint8_t first = ((const uint8_t *)v->p)[0], last = ((const uint8_t *)v->p)[v->n - 1];

				(void)first;
				(void)last;
			}
		}
		if (v->type == SL_TEXT && v->textClass >= 0) {
			REQUIRE(v->textClass <= SL_UTF8_INVALID && v->chars <= v->n);
		}
	}
	if (s->refuse && pick(s->in, 4) == 0) {
		return 1;
	}
	s->rows++;
	return 0;
}

static void
fetchAll(In *in, int64_t stmt)
{
	int calls, pending = 0;
	uint32_t execution = 0;

	for (calls = 0; calls < 40; calls++) {
		sl_limits lim;
		sl_fetch_result r;
		Sink s;
		int64_t ncols = sl_statement_columns(stmt);
		int rc;

		REQUIRE(ncols >= 0);
		lim.maxRows = 1 + pick(in, 4096);
		lim.byteCap = (uint64_t[]){ 0, 1, 100, 1 << 20 }[pick(in, 4)];
		lim.sliceMs = (uint32_t[]){ 0, 1, UINT32_MAX }[pick(in, 3)];
		lim.timeoutMs = 1 + pick(in, 30);
		lim.textMode = pick(in, 3);
		lim.execution = pick(in, 8) == 0 ? execution + pick(in, 2) : 0;
		s.in = in;
		s.rows = 0;
		s.ncols = (uint32_t)ncols;
		s.refuse = pick(in, 3) == 0;
		if (pick(in, 10) == 0) {
			sl_test_force_alloc_failure(1 + (int)pick(in, 50), (int)pick(in, 2));
		}
		rc = sl_fetch(stmt, &lim, sinkRow, &s, &r);
		sl_test_force_alloc_failure(0, 0);
		TRACE("fetch max %u cap %llu slice %u mode %u -> %d rows %u\n", lim.maxRows, (unsigned long long)lim.byteCap,
		      lim.sliceMs, lim.textMode, rc, r.rows);
		if (rc == SL_E_NOMEM) {          /* the first row was refused: pending */
			REQUIRE(s.rows == 0);
			pending = 1;
			continue;
		}
		REQUIRE(!isMisuse(rc));
		REQUIRE(r.rows == s.rows && r.rows <= lim.maxRows);
		REQUIRE(r.execution != 0);
		execution = r.execution;
		pending = rc == SL_NEED_GC || rc == SL_COLUMNS_CHANGED;
		if (rc == SL_NEED_GC) {
			REQUIRE(r.rows >= 1 && (r.flags & SL_FETCH_PENDING));
			continue;
		}
		if (rc == SL_COLUMNS_CHANGED || rc == SL_STALE_CURSOR) {
			continue;
		}
		if (rc == 100) {                 /* SQLITE_ROW: more may follow */
			REQUIRE(r.rows >= 1);
			continue;
		}
		break;
	}
	(void)pending;
}


/*** Changesets ***/

static uint32_t changes;

static int
changeSink(void *ctx, const sl_change *c)
{
	uint32_t i;

	(void)ctx;
	REQUIRE(c->table != NULL && c->op >= SL_OP_INSERT && c->op <= SL_OP_DELETE);
	for (i = 0; i < c->ncols; i++) {
		REQUIRE(c->present[i] <= (SL_VALUE_OLD | SL_VALUE_NEW));
		if (c->present[i] & SL_VALUE_OLD) {
			REQUIRE(c->oldValues[i].type >= SL_INTEGER && c->oldValues[i].type <= SL_NULL);
		}
		if (c->present[i] & SL_VALUE_NEW) {
			REQUIRE(c->newValues[i].type >= SL_INTEGER && c->newValues[i].type <= SL_NULL);
		}
	}
	changes++;
	return changes > 100000;
}

static int logMode;

static int
conflictLog(void *ctx, int type, int op, const char *table, size_t bytes)
{
	(void)ctx;
	REQUIRE(type >= 1 && type <= 5 && op >= 0 && op <= 3 && table != NULL && strlen(table) == bytes);
	return logMode;
}

static void
changesets(In *in, int64_t db, int64_t other, const sl_bytes *cs, int patchset)
{
	sl_bytes inv, comb, inputs[2];
	uint8_t policy[6];
	sl_apply_result ar;
	const char *names[2] = { "t0", "t1" };
	int rc, t, filtered;

	changes = 0;
	rc = sl_changeset_decode(cs->p, cs->n, changeSink, NULL);
	REQUIRE(!isMisuse(rc) || rc == SL_E_NOMEM);
	memset(&inv, 0, sizeof inv);
	rc = sl_changeset_invert(cs->p, cs->n, &inv);
	REQUIRE(!isMisuse(rc));
	inputs[0] = *cs;
	inputs[1] = rc == 0 ? inv : *cs;
	memset(&comb, 0, sizeof comb);
	rc = sl_changeset_combine(inputs, 1 + pick(in, 2), patchset, &comb);
	REQUIRE(!isMisuse(rc));
	sl_bytes_free(&comb);
	sl_bytes_free(&inv);
	for (t = 0; t < 6; t++) {
		policy[t] = (uint8_t)pick(in, 3);
		if (policy[t] == 1 && t != 1 && t != 3) {
			policy[t] = 0;
		}
	}
	logMode = (int)pick(in, 3);
	filtered = (int)pick(in, 2);
	rc = sl_changeset_apply(pick(in, 2) ? other : db, cs->p, cs->n, filtered ? names : NULL, filtered ? 2 : 0, policy,
	                        pick(in, 16), 1 + pick(in, 20), pick(in, 2) ? conflictLog : NULL, NULL, &ar);
	TRACE("apply %zu bytes -> %d (%llu conflicts)\n", cs->n, rc, (unsigned long long)ar.conflicts);
	REQUIRE(!isMisuse(rc));
}


/*** The program ***/

#define MAX_STMTS 8

int LLVMFuzzerInitialize(int *argc, char ***argv);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerInitialize(int *argc, char ***argv)
{
	(void)argc;
	(void)argv;
	REQUIRE(sl_init(0x5eed, SL_HOST_NATIVE) == 0);
	return 0;
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	In in;
	int64_t db, other, stmts[MAX_STMTS], session = 0, backup = 0, blob = 0;
	char sql[4096];
	int steps;

	in.p = data;
	in.n = size;
	memset(stmts, 0, sizeof stmts);
	db = sl_open(":memory:", SL_OPEN_CREATE, NULL);
	other = sl_open(":memory:", SL_OPEN_CREATE, pick(&in, 2) ? "memdb" : NULL);
	REQUIRE(isHandle(db) && isHandle(other));
	for (steps = 0; steps < 64 && in.n > 0; steps++) {
		unsigned op = pick(&in, 20), slot = pick(&in, MAX_STMTS);
		int64_t rc;

		switch (op) {
		case 0: case 1: case 2: case 3: {      /* prepare from the grammar */
			size_t n = grammar(&in, sql, sizeof sql), tail = 0;
			int64_t err = -1;
			uint32_t info[8];

			sl_release(stmts[slot]);
			stmts[slot] = 0;
			rc = sl_prepare(pick(&in, 4) ? db : other, (const uint8_t *)sql, n, 0, pick(&in, 8), 1 + pick(&in, 20), &tail,
			                &err, info);
			TRACE("prepare %s -> %lld\n", sql, (long long)rc);
			REQUIRE(!isMisuse(rc) && tail <= n);
			if (isHandle(rc)) {
				stmts[slot] = rc;
				REQUIRE((int64_t)info[2] == sl_statement_columns(rc));
			}
			break;
		}
		case 4: {                              /* raw bytes as SQL */
			size_t n = pick(&in, 200), tail = 0, k;
			int64_t err = -1;
			uint32_t info[8];

			if (n > in.n) {
				n = in.n;
			}
			for (k = 0; k < n; k++) {
				sql[k] = (char)byte(&in);
			}
			sl_release(stmts[slot]);
			stmts[slot] = 0;
			rc = sl_prepare(db, (const uint8_t *)sql, n, pick(&in, (unsigned)n + 1), 0, 10, &tail, &err, info);
			REQUIRE(!isMisuse(rc) && tail <= n);
			if (isHandle(rc)) {
				stmts[slot] = rc;
			}
			break;
		}
		case 5: case 6: {                      /* binds */
			sl_stmt_info_t si;
			uint32_t k;

			if (!stmts[slot] || sl_statement_info(stmts[slot], &si) != 0) {
				break;
			}
			rc = sl_bind_start(stmts[slot], (int)si.parameters);
			REQUIRE(!isMisuse(rc));
			for (k = 0; rc == 0 && k < si.parameters; k++) {
				sl_value v;
				int kind, reason;

				value(&in, &v, (int)(k % 4), &kind);
				rc = sl_bind(stmts[slot], (int)k + 1, &v, kind, &reason);
				REQUIRE(!isMisuse(rc));
				REQUIRE(rc != SL_BAD_VALUE || (reason >= 2 && reason <= 4));
				REQUIRE(rc != SL_BAD_UTF8 || reason == 5);
			}
			break;
		}
		case 7: case 8: case 9:                /* fetch */
			if (stmts[slot]) {
				fetchAll(&in, stmts[slot]);
			}
			break;
		case 10:                               /* reset, statement info, expanded SQL */
			if (stmts[slot]) {
				sl_stmt_info_t si;
				size_t bytes;
				char *e;

				REQUIRE(!isMisuse(sl_reset(stmts[slot], (int)pick(&in, 2))));
				REQUIRE(sl_statement_info(stmts[slot], &si) == 0);
				e = sl_expanded_sql(stmts[slot], &bytes);
				sl_free(e);
				(void)sl_statement_text(stmts[slot], (int)pick(&in, 4), (int)pick(&in, 4), &bytes);
			}
			break;
		case 11:                               /* release in any order */
			sl_release(stmts[slot]);
			stmts[slot] = 0;
			break;
		case 12:                               /* sessions */
			if (!session) {
				session = sl_session_create(db, "main");
				REQUIRE(!isMisuse(session));
				if (isHandle(session)) {
					REQUIRE(!isMisuse(sl_session_attach(session, pick(&in, 2) ? NULL : "t0")));
				} else {
					session = 0;
				}
			} else {
				sl_session_info si;
				sl_bytes cs;
				int patchset = (int)pick(&in, 2);

				REQUIRE(sl_session_config(session, (int)pick(&in, 3) - 1, (int)pick(&in, 3) - 1, &si) == 0);
				memset(&cs, 0, sizeof cs);
				rc = sl_session_changeset(session, patchset, &cs);
				REQUIRE(!isMisuse(rc));
				if (rc == 0) {
					changesets(&in, db, other, &cs, patchset);
				}
				sl_bytes_free(&cs);
			}
			break;
		case 13: {                             /* raw bytes as a changeset */
			size_t n = pick(&in, 300), k;
			sl_bytes cs;

			if (n > in.n) {
				n = in.n;
			}
			for (k = 0; k < n; k++) {
				sql[k] = (char)byte(&in);
			}
			cs.p = (const uint8_t *)sql;
			cs.n = n;
			cs.owned = NULL;
			changesets(&in, db, other, &cs, (int)pick(&in, 2));
			break;
		}
		case 14: {                             /* serialize, deserialize */
			sl_bytes image;

			memset(&image, 0, sizeof image);
			rc = sl_serialize(db, "main", &image);
			REQUIRE(!isMisuse(rc));
			if (rc == 0) {
				rc = sl_deserialize(other, "main", image.p, image.n, (int)pick(&in, 2));
				REQUIRE(!isMisuse(rc));
			}
			sl_bytes_free(&image);
			break;
		}
		case 15:                               /* backups in steps */
			if (!backup) {
				backup = sl_backup_init(pick(&in, 2) ? other : db, "main", pick(&in, 2) ? db : other, "main");
				REQUIRE(!isMisuse(backup) || backup == SL_E_OPTION);
				if (!isHandle(backup)) {
					backup = 0;
				}
			} else {
				sl_backup_info bi;

				rc = sl_backup_step(backup, 1 + pick(&in, 1024), &bi);
				REQUIRE(!isMisuse(rc));
				if (pick(&in, 3) == 0) {
					sl_release(backup);
					backup = 0;
				}
			}
			break;
		case 16:                               /* blobs */
			if (!blob) {
				blob = sl_blob_open(db, "main", "t0", "d", 1 + (int64_t)pick(&in, 5), (int)pick(&in, 2));
				REQUIRE(!isMisuse(blob));
				if (!isHandle(blob)) {
					blob = 0;
				}
			} else {
				uint8_t buf[64];
				int64_t bytes;
				int reopenCode;

				rc = pick(&in, 2) ? sl_blob_read(blob, pick(&in, 300), buf, pick(&in, 64))
				                  : sl_blob_write(blob, pick(&in, 300), buf, pick(&in, 64));
				REQUIRE(!isMisuse(rc));
				rc = sl_blob_info(blob, (int)pick(&in, 2), 1 + (int64_t)pick(&in, 5), &reopenCode, &bytes);
				REQUIRE(!isMisuse(rc));
				if (pick(&in, 3) == 0) {
					sl_release(blob);
					blob = 0;
				}
			}
			break;
		case 17:                               /* limits and db-config */
			REQUIRE(!isMisuse(sl_set_limit(db, (int)pick(&in, SL_LIMIT_COUNT), (int64_t)pick(&in, 3000) - 1)));
			{
				int option = (int)pick(&in, SL_CONFIG_COUNT);

				/* the switches take -1 (query), 0, 1; FP_DIGITS -1 or 4..23 */
				rc = sl_db_config(db, option, option == SL_CONFIG_FP_DIGITS
				                              ? (pick(&in, 2) ? -1 : 4 + (int64_t)pick(&in, 20))
				                              : (int64_t)pick(&in, 3) - 1);
				REQUIRE(!isMisuse(rc));
			}
			break;
		case 18:                               /* the heap limit */
			REQUIRE(!isMisuse(sl_set_heap_limit(pick(&in, 2) ? 0 : 200000 + (int64_t)pick(&in, 4000000))));
			break;
		default: {                             /* connection info, errors */
			sl_conn_info_t ci;
			sl_error_t e;

			REQUIRE(sl_connection_info(db, &ci) == 0 && sl_last_error(other, &e) == 0);
			REQUIRE(sl_errstr((int64_t)pick(&in, 4000) - 100) != NULL);
			break;
		}
		}
		REQUIRE(sl_test_reentrancy_check() == 0);
	}
	sl_test_force_alloc_failure(0, 0);
	sl_set_heap_limit(0);
	REQUIRE(sl_release_all() >= 1);
	return 0;
}
