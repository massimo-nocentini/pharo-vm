/* stacktest.c -- the deep SQL shapes of the stack lanes (tests/run-c-tests.sh
 * stack-native and stack-wasm; SPEC 5.1 and 2.5, CS-m12, K C2 and G5) run
 * through the SQLitePlugin's engine at the platform's clamps: every one must
 * answer or fail cleanly with an SQLite error, never overflow a stack.
 *
 *   stacktest            the cases, one line each; exit 0 when all are clean
 *   stacktest --control  a LIKE at SQLite's own defaults on a connection
 *                        without the plugin's clamps: it must overflow (the
 *                        lane then sees the process die), which proves that
 *                        the lane can see an overflow at all
 *
 * Natively every case runs on a thread of its own with a 2 MiB stack (the
 * stack of macOS's --worker thread and MinGW's default reserve, K G8),
 * painted beforehand, above a PROT_NONE guard page, so the peak is measured
 * and an overflow stops the process instead of corrupting memory.  In
 * WebAssembly the lane runs this under node --liftoff-only
 * --stack-size=900, the browsers' worker model of tests/wasm/lanes/
 * 30-engines.sh: SQLite's recursion uses V8's native stack there, and an
 * overflow is a RangeError trap.
 *
 * The cases: LIKE and GLOB at the pattern cap of section 10 (200 natively,
 * 100 on Emscripten) and one above it (refused); the view chain at
 * EXPR_DEPTH - 2 and beyond it (refused); (1+(1+...)) 831 deep and
 * ((...(1)...)) 2,493 deep (the parser's own limits, K C3); JSON 1000
 * levels; and the shapes EXPR_DEPTH does not bound (CS-m12): compound
 * SELECTs of 500 terms (UNION ALL, UNION, EXCEPT, with and without ORDER
 * BY), CTE chains of 250, 1000 and 4000, FROM- and scalar-subquery nesting
 * of 250, 1000 and 4000, abs() nested to EXPR_DEPTH, a recursive trigger at
 * TRIGGER_DEPTH and one frame deeper (refused), FTS5 parentheses and an FTS5 expression of 2000 terms; and the C
 * recursions that COLUMN and TRIGGER_DEPTH bound (slPrivate.h): a chain of
 * distinct triggers and a chain of ON DELETE CASCADE foreign keys at the
 * depth cap and one above it (refused), a chain of virtual generated
 * columns at the COLUMN cap and above it (refused), and the three nested:
 * a trigger chain at the cap whose last trigger reads the generated-column
 * chain at the cap through a view chain at EXPR_DEPTH (views with LIMIT,
 * so that none is flattened).
 */

#if !defined(__EMSCRIPTEN__)
# define _POSIX_C_SOURCE 200809L	/* mmap, mprotect, pthread_attr_setstack */
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sqlite3.h"
#include "slEngine.h"

#ifdef __EMSCRIPTEN__
# define WASM 1
#else
# define WASM 0
# include <pthread.h>
# include <sys/mman.h>
#endif

#define THREAD_STACK (2u << 20)

typedef struct {
	char label[64];
	char *setup;              /* run first on the same connection (sqlite3_exec), or NULL */
	char *sql;
	int expect;               /* 0 any clean answer, 101 DONE, 1 an error */
	int rc;                   /* the engine's answer: SQLITE_DONE or SQLite's code */
	char message[120];
	size_t peak;              /* natively: the bytes of stack used */
} Case;

/* a string of n copies of unit between pre and mid, then n copies of post */
static char *
repeat(const char *pre, const char *unit, int n, const char *mid, const char *post)
{
	size_t length = strlen(pre) + (size_t)n * (strlen(unit) + strlen(post)) + strlen(mid) + 16;   /* room for a tail */
	char *s = malloc(length), *p = s;
	int i;

	p += sprintf(p, "%s", pre);
	for (i = 0; i < n; i++) {
		p += sprintf(p, "%s", unit);
	}
	p += sprintf(p, "%s", mid);
	for (i = 0; i < n; i++) {
		p += sprintf(p, "%s", post);
	}
	return s;
}

static int
sink(void *ctx, const sl_value *row, uint32_t ncols)
{
	(void)ctx;
	(void)row;
	(void)ncols;
	return 0;
}

/* runs one case on a new connection of the engine */
static void
runCase(Case *c)
{
	int64_t db = sl_open(":memory:", SL_OPEN_CREATE, NULL), st;
	sqlite3 *raw = sl_test_raw(db);
	size_t tail;
	int64_t err;
	uint32_t info[8];
	sl_limits lim;
	sl_fetch_result r;
	int rc;

	c->message[0] = 0;
	if (raw == NULL) {
		c->rc = -1;
		snprintf(c->message, sizeof c->message, "open answered %lld", (long long)db);
		return;
	}
	if (c->setup != NULL && sqlite3_exec(raw, c->setup, NULL, NULL, NULL) != SQLITE_OK) {
		c->rc = -2;
		snprintf(c->message, sizeof c->message, "setup: %s", sqlite3_errmsg(raw));
		sl_release(db);
		return;
	}
	st = sl_prepare(db, (const uint8_t *)c->sql, strlen(c->sql), 0, 0, 0, &tail, &err, info);
	if (st < (INT64_C(1) << 56)) {
		c->rc = (int)st;
		snprintf(c->message, sizeof c->message, "%s", sqlite3_errmsg(raw));
		sl_release(db);
		return;
	}
	memset(&lim, 0, sizeof lim);
	lim.maxRows = 64;
	do {
		rc = sl_fetch(st, &lim, sink, NULL, &r);
	} while (rc == SQLITE_ROW);
	c->rc = rc;
	if (rc != SQLITE_DONE) {
		snprintf(c->message, sizeof c->message, "%s", sqlite3_errmsg(raw));
	}
	sl_release(st);
	sl_release(db);
}

#if !WASM
static void *
body(void *p)
{
	runCase(p);
	return NULL;
}

/* runs fn(arg) on a thread whose 2 MiB stack lies above a guard page: the
   bytes of stack it used */
static size_t
onThread(void *arg, void *(*fn)(void *))
{
	size_t page = 4096, i = 0;
	unsigned char *region = mmap(NULL, THREAD_STACK + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	unsigned char *stack = region + page;
	pthread_attr_t attr;
	pthread_t t;

	if (region == MAP_FAILED) {
		printf("stacktest: mmap failed\n");
		exit(2);
	}
	mprotect(region, page, PROT_NONE);
	memset(stack, 0xA5, THREAD_STACK);
	pthread_attr_init(&attr);
	pthread_attr_setstack(&attr, stack, THREAD_STACK);
	if (pthread_create(&t, &attr, fn, arg) != 0) {
		printf("stacktest: pthread_create failed\n");
		exit(2);
	}
	pthread_join(t, NULL);
	while (i < THREAD_STACK && stack[i] == 0xA5) {
		i++;
	}
	munmap(region, THREAD_STACK + page);
	return THREAD_STACK - i;
}
#endif

/* K C2: a LIKE of n '%a' pairs against n 'a' and a 'b', on a connection
   without the plugin (SQLite's LIKE_PATTERN_LENGTH 50,000) */
static void *
control(void *p)
{
	int n = *(int *)p, rc;
	sqlite3 *db = NULL;
	char *sql = malloc((size_t)n * 3 + 64), *s = sql;
	sqlite3_stmt *st = NULL;
	int i;

	s += sprintf(s, "SELECT '");
	for (i = 0; i < n; i++) {
		*s++ = 'a';
	}
	s += sprintf(s, "b' LIKE '");
	for (i = 0; i < n; i++) {
		*s++ = '%';
		*s++ = 'a';
	}
	sprintf(s, "%%c'");
	sqlite3_open_v2(":memory:", &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
	rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
	if (rc == SQLITE_OK) {
		rc = sqlite3_step(st);
	}
	printf("control: %d pairs answered %d (%s): no overflow\n", n, rc, sqlite3_errmsg(db));
	sqlite3_finalize(st);
	sqlite3_close(db);
	free(sql);
	return NULL;
}

static int ncases;
static Case cases[64];

static Case *
add(const char *label, char *setup, char *sql, int expect)
{
	Case *c = &cases[ncases++];

	memset(c, 0, sizeof *c);
	snprintf(c->label, sizeof c->label, "%s", label);
	c->setup = setup;
	c->sql = sql;
	c->expect = expect;
	return c;
}

int
main(int argc, char **argv)
{
	sl_info_t info;
	int cap, depth, columns, triggers, i, k, bad = 0;
	size_t worst = 0;
	char label[64], *s, *p;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc > 1 && strcmp(argv[1], "--control") == 0) {
		int n = WASM ? 6000 : 24999;
#if WASM
		control(&n);
#else
		onThread(&n, control);
#endif
		return 0;      /* reached only when nothing overflowed: the lane fails */
	}
	if (argc > 1) {
		printf("usage: stacktest [--control]\n");
		return 2;
	}
	if (sl_init(UINT64_C(0x57AC4), WASM ? SL_HOST_NODE : SL_HOST_NATIVE) != 0) {
		printf("stacktest: sl_init failed\n");
		return 1;
	}
	sl_info(&info);
	cap = (int)info.limitCaps[SL_LIMIT_LIKE_PATTERN_LENGTH];
	depth = (int)info.limitCaps[SL_LIMIT_EXPR_DEPTH];
	columns = (int)info.limitCaps[SL_LIMIT_COLUMN];
	triggers = (int)info.limitCaps[SL_LIMIT_TRIGGER_DEPTH];
	printf("-- stack: platform %s, LIKE_PATTERN_LENGTH %d, EXPR_DEPTH %d, COLUMN %d, TRIGGER_DEPTH %d%s\n",
	       info.platform, cap, depth, columns, triggers, WASM ? "" : ", 2 MiB thread stacks");

	/* LIKE and GLOB at the cap (cap/2 - 1 '%a' pairs and '%c'), and one pair more */
	for (k = 0; k < 2; k++) {
		const char *op = k ? "GLOB" : "LIKE", *any = k ? "*" : "%";
		int pairs;

		for (pairs = cap / 2 - 1; pairs <= cap / 2; pairs++) {
			s = malloc((size_t)cap * 4 + 64);
			p = s;
			p += sprintf(p, "SELECT printf('%%.*c', %d, 'a') || 'b' %s '", 10 * cap, op);
			for (i = 0; i < pairs; i++) {
				p += sprintf(p, "%sa", any);
			}
			sprintf(p, "%sc'", any);
			snprintf(label, sizeof label, "%s of %d characters", op, 2 * pairs + 2);
			add(label, NULL, s, pairs < cap / 2 ? 101 : 1);
		}
	}
	/* the view chain to EXPR_DEPTH - 2 and beyond (K G5) */
	for (k = 0; k < 2; k++) {
		int n = k ? depth + 10 : depth - 2;
		char *setup = malloc((size_t)n * 64 + 64), *q = malloc(64);

		p = setup;
		p += sprintf(p, "CREATE VIEW v0 AS SELECT 1 AS x;");
		for (i = 1; i < n; i++) {
			p += sprintf(p, "CREATE VIEW v%d AS SELECT x FROM v%d;", i, i - 1);
		}
		sprintf(q, "SELECT x FROM v%d", n - 1);
		snprintf(label, sizeof label, "view chain %d", n);
		add(label, setup, q, k ? 1 : 101);
	}
	/* the parser's own limits (K C3) */
	add("(1+(1+...)) 831 deep", NULL, repeat("SELECT ", "(1+", 831, "1", ")"), 0);
	add("((...(1)...)) 2,493 deep", NULL, repeat("SELECT ", "(", 2493, "1", ")"), 101);
	/* JSON 1000 levels */
	add("json_valid of 1000 nested arrays", NULL, repeat("SELECT json_valid('", "[", 1000, "1", "]"), 0);
	strcat(cases[ncases - 1].sql, "')");
	add("json_extract of 1000 nested arrays", NULL, repeat("SELECT json_extract('", "[", 1000, "1", "]"), 0);
	strcat(cases[ncases - 1].sql, "', '$')");
	/* compound SELECTs of 500 terms (SQLite's COMPOUND_SELECT) */
	{
		static const char *const ops[] = { " UNION ALL SELECT 1", " UNION SELECT 1", " EXCEPT SELECT 1" };

		for (k = 0; k < 3; k++) {
			int order;

			for (order = 0; order < 2; order++) {
				s = malloc(500 * 24 + 64);
				p = s;
				p += sprintf(p, "SELECT 1");
				for (i = 1; i < 500; i++) {
					p += sprintf(p, "%s", ops[k]);
				}
				if (order) {
					sprintf(p, " ORDER BY 1");
				}
				snprintf(label, sizeof label, "compound 500:%s%s", ops[k], order ? " ORDER BY" : "");
				add(label, NULL, s, 0);
			}
		}
	}
	/* CTE chains, FROM- and scalar-subquery nesting of 250, 1000 and 4000 */
	{
		static const int n[] = { 250, 1000, 4000 };

		for (k = 0; k < 3; k++) {
			s = malloc((size_t)n[k] * 64 + 64);
			p = s;
			p += sprintf(p, "WITH c0(x) AS (SELECT 1)");
			for (i = 1; i < n[k]; i++) {
				p += sprintf(p, ", c%d(x) AS (SELECT x FROM c%d)", i, i - 1);
			}
			sprintf(p, " SELECT x FROM c%d", n[k] - 1);
			snprintf(label, sizeof label, "CTE chain %d", n[k]);
			add(label, NULL, s, 0);
		}
		for (k = 0; k < 3; k++) {
			snprintf(label, sizeof label, "FROM-subquery nesting %d", n[k]);
			add(label, NULL, repeat("", "SELECT * FROM (", n[k], "SELECT 1", ")"), 0);
		}
		for (k = 0; k < 3; k++) {
			snprintf(label, sizeof label, "scalar subquery nesting %d", n[k]);
			add(label, NULL, repeat("SELECT ", "(SELECT ", n[k], "1", ")"), 0);
		}
	}
	snprintf(label, sizeof label, "abs(abs(...)) %d", depth - 2);
	add(label, NULL, repeat("SELECT ", "abs(", depth - 2, "1", ")"), 0);
	/* a recursive trigger runs in one interpreter loop (OP_Program), not
	   C-recursively, but TRIGGER_DEPTH bounds its frames too (with the
	   top-level statement's, TRIGGER_DEPTH), and one more is refused */
	for (k = 0; k < 2; k++) {
		char *setup = malloc(256);

		snprintf(setup, 256, "PRAGMA recursive_triggers=1; CREATE TABLE t(n);"
		         " CREATE TRIGGER tr AFTER INSERT ON t WHEN new.n < %d BEGIN INSERT INTO t VALUES(new.n + 1); END;",
		         triggers + k);
		snprintf(label, sizeof label, "recursive trigger of %d frames", triggers - 1 + k);
		add(label, setup, (char *)"INSERT INTO t VALUES(1)", k ? 1 : 101);
	}
	/* chains of distinct triggers and of foreign-key actions: at the cap
	   (the INSERT or DELETE of t0 compiles `n' nested programs) and one
	   above it ("triggers nested too deep") */
	for (k = 0; k < 2; k++) {
		int n = k ? triggers + 1 : triggers;
		char *setup = malloc((size_t)n * 160 + 64);

		p = setup;
		p += sprintf(p, "CREATE TABLE t0(x);");
		for (i = 1; i <= n; i++) {
			p += sprintf(p, "CREATE TABLE t%d(x); CREATE TRIGGER g%d AFTER INSERT ON t%d BEGIN INSERT INTO t%d VALUES(new.x); END;",
			             i, i, i - 1, i);
		}
		snprintf(label, sizeof label, "chain of %d triggers", n);
		add(label, setup, (char *)"INSERT INTO t0 VALUES(1)", k ? 1 : 101);
	}
	for (k = 0; k < 2; k++) {
		int n = k ? triggers + 1 : triggers;
		char *setup = malloc((size_t)n * 100 + 128);

		p = setup;
		p += sprintf(p, "PRAGMA foreign_keys=ON; CREATE TABLE t0(x INTEGER PRIMARY KEY); INSERT INTO t0 VALUES(1);");
		for (i = 1; i <= n; i++) {
			p += sprintf(p, "CREATE TABLE t%d(x INTEGER PRIMARY KEY REFERENCES t%d(x) ON DELETE CASCADE);", i, i - 1);
		}
		snprintf(label, sizeof label, "ON DELETE CASCADE chain of %d", n);
		add(label, setup, (char *)"DELETE FROM t0", k ? 1 : 101);
	}
	/* a chain of virtual generated columns: at the cap, and above it (the
	   CREATE TABLE fails: "too many columns") */
	for (k = 0; k < 2; k++) {
		int n = k ? columns + 1 : columns;
		char *setup = malloc((size_t)n * 40 + 64), *q = malloc(64);

		p = setup;
		p += sprintf(p, "CREATE TABLE c(g0");
		for (i = 1; i < n; i++) {
			p += sprintf(p, ", g%d AS (g%d + 1)", i, i - 1);
		}
		sprintf(p, ")");
		if (k) {
			snprintf(label, sizeof label, "generated-column chain of %d", n);
			add(label, NULL, setup, 1);
		} else {
			strcat(setup, "; INSERT INTO c(g0) VALUES(1)");
			sprintf(q, "SELECT g%d FROM c", n - 1);
			snprintf(label, sizeof label, "generated-column chain of %d", n);
			add(label, setup, q, 101);
		}
	}
	/* the three nested: triggers to the cap, the last one reading the
	   generated-column chain through the view chain */
	{
		size_t size = (size_t)(triggers + columns + depth) * 160 + 512;
		char *setup = malloc(size);

		p = setup;
		p += sprintf(p, "CREATE TABLE z(x); CREATE TABLE c(g0");
		for (i = 1; i < columns; i++) {
			p += sprintf(p, ", g%d AS (g%d + 1)", i, i - 1);
		}
		p += sprintf(p, "); INSERT INTO c(g0) VALUES(1); CREATE VIEW v0 AS SELECT g%d AS x FROM c LIMIT 1;", columns - 1);
		for (i = 1; i < depth - 2; i++) {
			p += sprintf(p, "CREATE VIEW v%d AS SELECT x FROM v%d LIMIT 1;", i, i - 1);
		}
		p += sprintf(p, "CREATE TABLE t0(x);");
		for (i = 1; i < triggers; i++) {
			p += sprintf(p, "CREATE TABLE t%d(x); CREATE TRIGGER g%d AFTER INSERT ON t%d BEGIN INSERT INTO t%d VALUES(new.x); END;",
			             i, i, i - 1, i);
		}
		sprintf(p, "CREATE TRIGGER last AFTER INSERT ON t%d BEGIN INSERT INTO z SELECT x FROM v%d; END;", triggers - 1,
		        depth - 3);
		snprintf(label, sizeof label, "%d triggers, %d views, %d columns", triggers, depth - 2, columns);
		add(label, setup, (char *)"INSERT INTO t0 VALUES(1)", 101);
	}
	add("FTS5 MATCH, 1000 nested parentheses", "CREATE VIRTUAL TABLE f USING fts5(c); INSERT INTO f VALUES('a b')",
	    repeat("SELECT * FROM f WHERE f MATCH '", "(", 1000, "a", ")"), 1);
	strcat(cases[ncases - 1].sql, "'");
	s = malloc(40000);
	p = s;
	p += sprintf(p, "SELECT * FROM f WHERE f MATCH 'a");
	for (i = 0; i < 2000; i++) {
		p += sprintf(p, " NOT a");
	}
	sprintf(p, "'");
	add("FTS5 MATCH a NOT a ... 2000 terms", "CREATE VIRTUAL TABLE f USING fts5(c); INSERT INTO f VALUES('a b')", s, 1);

	for (i = 0; i < ncases; i++) {
		Case *c = &cases[i];
		int clean;

#if WASM
		runCase(c);
#else
		c->peak = onThread(c, body);
		worst = c->peak > worst ? c->peak : worst;
#endif
		clean = c->rc == SQLITE_DONE || (c->rc > 0 && c->rc < 256 * 256);
		if (!clean || (c->expect != 0 && (c->rc & 0xFF) != c->expect)) {
			bad++;
			printf("FAILED: ");
		}
		if (WASM) {
			printf("%-44s answer %3d  %s\n", c->label, c->rc, c->message);
		} else {
			printf("%-44s answer %3d  stack %7zu B  %s\n", c->label, c->rc, c->peak, c->message);
		}
	}
	sl_shutdown();
	if (!WASM) {
		printf("-- stack: deepest case %zu B of %u B\n", worst, THREAD_STACK);
	}
	printf("%d cases, %d failures\n", ncases, bad);
	return bad != 0;
}
