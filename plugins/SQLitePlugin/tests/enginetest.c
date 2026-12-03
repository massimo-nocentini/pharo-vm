/* enginetest.c -- tests of the SQLitePlugin's engine (src/engine) through
 * slEngine.h, as tests/run-c-tests.sh builds them (lanes engine, engine-gcc,
 * engine-uchar, engine-asan, engine-wasm), with -DSL_TESTING.  SQLite's own
 * sqlite3.h is included for the reference calls on the raw objects
 * (sl_test_raw) and for the constants.
 *
 *   enginetest [--dir DIR] [--measure]
 *
 * DIR is an empty directory for the test's database files (created when
 * missing).  Parts: info and the option-set smoke (FTS5, R*Tree, math,
 * JSON, mmap compiled out), open and hardening, URIs, pragmas, limits and
 * db-config, handles, the close cascade, memory, mmap and a file truncated
 * under a cursor, the UTF-8 helpers (work package 2); prepare (scripts,
 * tails, error offsets, NUL), binds (ownership, CS-M5), values, batches and
 * the pending row (a sink that refuses the n-th allocation), busy (CS-M8),
 * columns changed (CS-M2), table growth under a deadline (CS-M3), NULL text
 * (CS-M7), lost transactions (CS-M9), the stale cursor (CS-m5) and the
 * backup destination's refusal, files (journal modes, a spilling sort,
 * VACUUM) and the extensions through the engine (work package 3); the
 * plugin's instr and replace against SQLite's on random inputs, the time
 * slice, the deadline and the long opcodes of CS-M10, CS-M11 and CS-m7
 * (work package 4); backups (the destination's refusal of CS-M1, pages,
 * the source's writes carried), blobs, images (both serialize paths,
 * read-only, corrupt, allocation failures of CS-M5), sessions and
 * changesets (decode, invert, combine, every policy for every conflict
 * type, the log, the filter, 200,000 inserts applied and cut by a
 * timeout) and the cascade with children the engine made (work package
 * 5).
 *
 * --measure adds the measurements of work package 4 (lane 88's slice
 * query, the overshoot of cut aggregates, the progress handler's cost,
 * instr and replace against SQLite's), printed as "-- measure:" lines.
 *
 * The last lines printed are "answers <name> <digest> <count>" lines: a
 * digest of every answer that must not depend on the platform (statuses,
 * SQLite codes, query results, text helper results; never a cap, a size or
 * a time); run-c-tests.sh compares them between lanes.
 */

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
# define _POSIX_C_SOURCE 200809L	/* truncate, mkdir */
#endif

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sqlite3.h"
#include "slEngine.h"

#ifdef __EMSCRIPTEN__
# define WASM 1
#else
# define WASM 0
#endif

/* hidden engine functions the tests call directly (same executable) */
int sl_uri_refused(const char *uri);
int64_t sl_clock_us(void);

#define FLOATS_EXPECTED "1.5|1.0000000000000001e+300|1e-300|4.9406564584124654e-324|-0|3.4e+38|1.2000000000000001e-38;"

#define LIVE (WASM ? 1000 : 2000)

static int failures, checks;
static const char *dir = NULL;

static void
check(int ok, const char *format, ...)
{
	va_list args;

	checks++;
	if (ok) {
		return;
	}
	failures++;
	printf("FAILED: ");
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
	fflush(stdout);
}


/*** Answers digest (FNV-1a 64) ***/

typedef struct {
	const char *name;
	uint64_t h;
	uint64_t n;
} Digest;

static Digest answers = { "engine", 0, 0 };

static void
dput(Digest *d, int64_t v)
{
	unsigned char b[8];
	int i;

	memcpy(b, &v, sizeof b);
	if (d->h == 0) {
		d->h = UINT64_C(0xcbf29ce484222325);
	}
	for (i = 0; i < 8; i++) {
		d->h ^= b[i];
		d->h *= UINT64_C(0x100000001b3);
	}
	d->n++;
}

static void
dstr(Digest *d, const char *s)
{
	size_t i, n = strlen(s);

	dput(d, (int64_t)n);
	for (i = 0; i < n; i++) {
		dput(d, (unsigned char)s[i]);
	}
}


/*** Helpers ***/

static int
isHandle(int64_t h)
{
	return h >= (INT64_C(1) << 56) && h < (INT64_C(1) << 60);
}

static char *
path(const char *name)
{
	static char buffers[8][1024];
	static int next;
	char *b = buffers[next++ & 7];

	snprintf(b, sizeof buffers[0], "%s/%s", dir, name);
	return b;
}

static sqlite3 *
raw(int64_t db)
{
	return sl_test_raw(db);
}

/* sqlite3_exec on the raw connection: its code */
static int
ex(int64_t db, const char *sql)
{
	return sqlite3_exec(raw(db), sql, NULL, NULL, NULL);
}

/* the rows of sql, columns separated by '|' and rows by ';', or "E<code>" */
static const char *
val(int64_t db, const char *sql)
{
	static char out[4096];
	sqlite3_stmt *st = NULL;
	size_t w = 0;
	int rc, rows = 0;

	out[0] = 0;
	rc = sqlite3_prepare_v3(raw(db), sql, -1, 0, &st, NULL);
	if (rc != SQLITE_OK) {
		snprintf(out, sizeof out, "E%d", rc);
		return out;
	}
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		int i;

		for (i = 0; i < sqlite3_column_count(st); i++) {
			const char *t = (const char *)sqlite3_column_text(st, i);

			w += (size_t)snprintf(out + w, sizeof out - w, "%s%s", rows || i ? (i ? "|" : ";") : "",
			                      t != NULL ? t : "NULL");
			if (w >= sizeof out) {
				w = sizeof out - 1;
			}
		}
		rows++;
	}
	sqlite3_finalize(st);
	if (rc != SQLITE_DONE) {
		snprintf(out, sizeof out, "E%d", rc);
	}
	return out;
}

/* the code of preparing sql on the raw connection (the statement is finalized) */
static int
prepareCode(int64_t db, const char *sql)
{
	sqlite3_stmt *st = NULL;
	int rc = sqlite3_prepare_v3(raw(db), sql, -1, 0, &st, NULL);

	sqlite3_finalize(st);
	return rc;
}

static void
removeFile(const char *name)
{
	char *p = path(name);
	char extra[1100];

	remove(p);
	snprintf(extra, sizeof extra, "%s-journal", p);
	remove(extra);
	snprintf(extra, sizeof extra, "%s-wal", p);
	remove(extra);
	snprintf(extra, sizeof extra, "%s-shm", p);
	remove(extra);
}

static int64_t
openFile(const char *name, uint32_t flags, const char *vfs)
{
	return sl_open(path(name), flags, vfs);
}

static int64_t
memoryDb(void)
{
	int64_t h = sl_open(":memory:", SL_OPEN_CREATE, NULL);

	check(isHandle(h), "open :memory: answers %lld", (long long)h);
	return h;
}

static uint64_t
stat1(int slot)
{
	uint64_t s[SL_STAT_SLOTS];

	sl_stats(s);
	return s[slot];
}


/*** Info and the option set (SPEC 2.2, 3.10.1) ***/

static int
hasOption(const char *name)
{
	int i;
	const char *o;

	for (i = 0; (o = sl_compile_option(i)) != NULL; i++) {
		if (strcmp(o, name) == 0) {
			return 1;
		}
	}
	return 0;
}

static void
testInfo(void)
{
	sl_info_t info;
	int i;
	static const char *const on[] = {
		/* DEFAULT_MEMSTATUS=1 and TRUSTED_SCHEMA=0 are not recorded (checked by
		   their effect: sqlite3_memory_used, the db config of testOpen) */
		"THREADSAFE=0", "DQS=0", "OMIT_LOAD_EXTENSION", "OMIT_DEPRECATED",
		"OMIT_SHARED_CACHE", "LIKE_DOESNT_MATCH_BLOBS", "DEFAULT_WAL_SYNCHRONOUS=1", "STRICT_SUBTYPE",
		"MAX_EXPR_DEPTH=1000", "USE_ALLOCA", "MAX_MMAP_SIZE=0", "ENABLE_FTS5",
		"ENABLE_RTREE", "ENABLE_MATH_FUNCTIONS", "ENABLE_SESSION", "ENABLE_PREUPDATE_HOOK", NULL
	};
	static const char *const off[] = {
		"DEBUG", "DEFAULT_MEMSTATUS=0", "OMIT_PROGRESS_CALLBACK", "OMIT_UTF16", "OMIT_JSON", "OMIT_DECLTYPE",
		"ENABLE_STMT_SCANSTATUS", "ENABLE_API_ARMOR", NULL
	};

	sl_info(&info);
	check(info.protocol == 1 && strcmp(info.pluginVersion, "SQLitePlugin 1.0") == 0, "info: protocol %u %s",
	      info.protocol, info.pluginVersion);
	check(strcmp(info.sqliteVersion, "3.54.1") == 0, "info: version %s", info.sqliteVersion);
	check(strcmp(info.platform, WASM ? "emscripten" : "native") == 0, "info: platform %s", info.platform);
	check(info.threadsafe == 0, "info: threadsafe %d", info.threadsafe);
	check(info.heapCap == (WASM ? INT64_C(64) << 20 : INT64_C(1) << 30) && info.heapLimit == info.heapCap,
	      "info: heap cap %lld, limit %lld", (long long)info.heapCap, (long long)info.heapLimit);
	check(info.limitCaps[SL_LIMIT_LIKE_PATTERN_LENGTH] == (WASM ? 100 : 200)
	      && info.limitCaps[SL_LIMIT_EXPR_DEPTH] == (WASM ? 250 : 1000)
	      && info.limitCaps[SL_LIMIT_LENGTH] == (WASM ? INT64_C(32) << 20 : INT64_C(256) << 20)
	      && info.limitCaps[SL_LIMIT_SQL_LENGTH] == (WASM ? INT64_C(4) << 20 : INT64_C(16) << 20)
	      && info.limitCaps[SL_LIMIT_ATTACHED] == 10 && info.limitsAtOpen[SL_LIMIT_ATTACHED] == 0
	      && info.limitCaps[SL_LIMIT_PARSER_DEPTH] == 2500
	      && info.limitCaps[SL_LIMIT_COLUMN] == (WASM ? 300 : 600) && info.limitsAtOpen[SL_LIMIT_COLUMN] == info.limitCaps[SL_LIMIT_COLUMN]
	      && info.limitCaps[SL_LIMIT_TRIGGER_DEPTH] == (WASM ? 200 : 400)
	      && info.limitsAtOpen[SL_LIMIT_TRIGGER_DEPTH] == info.limitCaps[SL_LIMIT_TRIGGER_DEPTH]
	      && info.limitCaps[SL_LIMIT_COMPOUND_SELECT] == 500,
	      "info: limit caps");
	check(info.timeSliceMs == (WASM ? 20u : 50u) && info.defaultRows == 256 && info.maxRows == 4096
	      && info.defaultByteCap == 1u << 20 && info.progressPeriod == 1000 && info.maxHandles == 1u << 20,
	      "info: defaults");
	check(strcmp(info.defaultVfs, "unix") == 0, "info: default VFS %s", info.defaultVfs);
	for (i = 0; on[i] != NULL; i++) {
		check(hasOption(on[i]), "info: compile option %s missing", on[i]);
	}
	for (i = 0; off[i] != NULL; i++) {
		check(!hasOption(off[i]), "info: compile option %s present", off[i]);
	}
	check(info.compileOptions > 16, "info: %d compile options", info.compileOptions);
}

/* K G2's smoke of the option set, natively with SQLITE_MAX_MMAP_SIZE=0 */
static void
testSmoke(void)
{
	int64_t db = memoryDb();
	sqlite3_int64 mmap = -1;
	const char *v;

	check(sqlite3_memory_used() > 0, "smoke: SQLite counts no memory (MEMSTATUS)");
	check(ex(db, "CREATE VIRTUAL TABLE d USING fts5(body, tokenize='porter unicode61');"
	             "INSERT INTO d VALUES('he was running home'),('she runs fast'),('a walk'),('runner up');"
	             "CREATE VIRTUAL TABLE g USING fts5(body, tokenize='trigram');"
	             "INSERT INTO g VALUES('Smalltalk is talking'),('nothing here');"
	             "CREATE VIRTUAL TABLE r USING rtree(id, x0, x1, y0, y1);"
	             "INSERT INTO r VALUES(1, 0, 10, 0, 10),(2, 20, 30, 20, 30),(3, 5, 25, 5, 25);") == SQLITE_OK,
	      "smoke: setup %s", sqlite3_errmsg(raw(db)));
	v = val(db, "SELECT group_concat(body, ',') FROM (SELECT body FROM d WHERE d MATCH 'run' ORDER BY rowid)");
	check(strcmp(v, "he was running home,she runs fast") == 0, "smoke: fts5 porter %s", v);
	dstr(&answers, v);
	v = val(db, "SELECT body FROM g WHERE body LIKE '%talk%' ORDER BY rowid");
	check(strcmp(v, "Smalltalk is talking") == 0, "smoke: trigram %s", v);
	v = val(db, "SELECT highlight(d, 0, '[', ']') FROM d WHERE d MATCH 'run' ORDER BY bm25(d), rowid");
	check(strcmp(v, "she [runs] fast;he was [running] home") == 0 || strcmp(v, "he was [running] home;she [runs] fast") == 0,
	      "smoke: highlight/bm25 %s", v);
	v = val(db, "SELECT group_concat(id) FROM (SELECT id FROM r WHERE x1 >= 8 AND x0 <= 12 AND y1 >= 8 AND y0 <= 12 ORDER BY id)");
	check(strcmp(v, "1,3") == 0, "smoke: rtree %s", v);
	dstr(&answers, v);
	v = val(db, "SELECT sqrt(16), round(pi(), 5), log10(1000), mod(7, 3)");
	check(strcmp(v, "4.0|3.14159|3.0|1.0") == 0, "smoke: math %s", v);
	dstr(&answers, v);
	v = val(db, "SELECT json_extract('{\"a\":[1,2,{\"b\":\"x\"}]}', '$.a[2].b'), json_array_length('[1,2,3]')");
	check(strcmp(v, "x|3") == 0, "smoke: json %s", v);
	dstr(&answers, v);
	v = val(db, "SELECT sqlite_version()");
	check(strcmp(v, "3.54.1") == 0, "smoke: version %s", v);
	check(sqlite3_file_control(raw(db), "main", SQLITE_FCNTL_MMAP_SIZE, &mmap) == SQLITE_OK ? mmap == 0 : 1,
	      "smoke: mmap size %lld", (long long)mmap);
	check(sl_release(db) == 1, "smoke: release");
}


/*** Open and hardening, URIs, pragmas (SPEC 3.6, 3.15) ***/

static void
testOpen(void)
{
	int64_t db, other, h;
	int64_t v;
	sl_info_t info;
	int i, rc;
	const char *s;

	sl_info(&info);
	removeFile("main.db");
	removeFile("other.db");
	removeFile("new.db");
	removeFile("vac.db");
	db = openFile("other.db", SL_OPEN_CREATE, NULL);
	check(isHandle(db), "open: other.db %lld", (long long)db);
	check(ex(db, "CREATE TABLE t(x); INSERT INTO t VALUES(42)") == SQLITE_OK, "open: other.db table");
	sl_release(db);

	db = openFile("main.db", SL_OPEN_CREATE, NULL);
	check(isHandle(db), "open: main.db %lld", (long long)db);
	/* the hardening read back */
	check(sl_db_config(db, SL_CONFIG_DEFENSIVE, -1) == 1 && sl_db_config(db, SL_CONFIG_TRUSTED_SCHEMA, -1) == 0
	      && sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, -1) == 0
	      && sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, -1) == 0,
	      "open: hardening %lld %lld %lld %lld", (long long)sl_db_config(db, SL_CONFIG_DEFENSIVE, -1),
	      (long long)sl_db_config(db, SL_CONFIG_TRUSTED_SCHEMA, -1),
	      (long long)sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, -1),
	      (long long)sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, -1));
	check(sl_db_config(db, SL_CONFIG_FP_DIGITS, -1) == 17, "open: FP_DIGITS %lld",
	      (long long)sl_db_config(db, SL_CONFIG_FP_DIGITS, -1));
	for (i = 0; i < SL_LIMIT_COUNT; i++) {
		v = sl_set_limit(db, i, -1);
		check(v == info.limitsAtOpen[i], "open: limit %d is %lld, not %lld", i, (long long)v,
		      (long long)info.limitsAtOpen[i]);
	}
	check(ex(db, "CREATE TABLE t(x); INSERT INTO t VALUES(1)") == SQLITE_OK, "open: main.db table");

	/* ATTACH (new and existing), VACUUM INTO, writable_schema: all refused */
	{
		char sql[1400];

		snprintf(sql, sizeof sql, "ATTACH '%s' AS n", path("new.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH, "hardening: ATTACH of a new file answers %d %s", rc, sqlite3_errmsg(raw(db)));
		dput(&answers, rc);
		check(access(path("new.db"), F_OK) != 0, "hardening: ATTACH created new.db");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH, "hardening: ATTACH of an existing file answers %d", rc);
		dput(&answers, rc);
		snprintf(sql, sizeof sql, "VACUUM INTO '%s'", path("vac.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH && access(path("vac.db"), F_OK) != 0, "hardening: VACUUM INTO answers %d", rc);
		dput(&answers, rc);
		/* plain VACUUM attaches a temporary database: it keeps working */
		rc = ex(db, "VACUUM");
		check(rc == SQLITE_OK, "hardening: VACUUM answers %d %s", rc, sqlite3_errmsg(raw(db)));
		rc = ex(db, "ATTACH '' AS tmp1");
		check(rc == SQLITE_OK && ex(db, "DETACH tmp1") == SQLITE_OK, "hardening: ATTACH of a temporary database answers %d",
		      rc);
		dput(&answers, rc);
		rc = ex(db, "PRAGMA writable_schema=ON");
		check(rc == SQLITE_AUTH, "hardening: writable_schema answers %d", rc);
		rc = ex(db, "UPDATE sqlite_schema SET sql = 'x' WHERE name = 't'");
		check(rc == SQLITE_ERROR, "hardening: UPDATE sqlite_schema answers %d", rc);
		dput(&answers, rc);

		/* docs-api-6: ALLOW_ATTACH (allowAttach:) is the only switch.  Neither the ATTACHED limit nor the
		   two ATTACH switches open anything without it: the limit stays at the grant (0), and ATTACH of an
		   existing file and VACUUM INTO are still refused */
		check(sl_set_limit(db, SL_LIMIT_ATTACHED, 5) == 0 && sl_set_limit(db, SL_LIMIT_ATTACHED, -1) == 0,
		      "hardening: the ATTACHED limit is raised without a grant: %lld",
		      (long long)sl_set_limit(db, SL_LIMIT_ATTACHED, -1));
		check(sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, 1) == 1
		      && sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, 1) == 1, "hardening: switches on");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH, "hardening: ATTACH with the limit and switches, no grant, answers %d", rc);
		dput(&answers, rc);
		snprintf(sql, sizeof sql, "VACUUM INTO '%s'", path("vac.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH && access(path("vac.db"), F_OK) != 0, "hardening: VACUUM INTO without a grant answers %d",
		      rc);
		sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, 0);
		sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, 0);
		/* the grant 1: the limit 1 and both switches on */
		check(sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, -1) == 0 && sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 1) == 1
		      && sl_set_limit(db, SL_LIMIT_ATTACHED, -1) == 1 && sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, -1) == 1
		      && sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, -1) == 1, "hardening: the grant 1");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		check(ex(db, sql) == SQLITE_OK && ex(db, "INSERT INTO o.t VALUES(2)") == SQLITE_OK,
		      "hardening: write after allowAttach %s", sqlite3_errmsg(raw(db)));
		snprintf(sql, sizeof sql, "ATTACH '%s' AS n", path("new.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_ERROR, "hardening: a second ATTACH under the grant 1 answers %d", rc);
		dput(&answers, rc);
		check(ex(db, "DETACH o") == SQLITE_OK, "hardening: DETACH");
		/* attach-limit0-prepared-stmt: the authorizer runs at prepare time; an ATTACH prepared while the
		   switch was open is expired when the ATTACHED limit goes to 0, or the grant to 0 with both ATTACH
		   switches already off (no db->flags change), and its step prepares it again: refused.  Another
		   statement prepared before is prepared again too, and answers as before */
		{
			sqlite3_stmt *st = NULL, *other = NULL;
			int i2;

			for (i2 = 0; i2 < 2; i2++) {
				snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
				if (i2 == 1) {
					sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, 0);
					sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, 0);
				}
				rc = sqlite3_prepare_v2(raw(db), sql, -1, &st, NULL);
				check(rc == SQLITE_OK && sqlite3_prepare_v2(raw(db), "SELECT max(x) FROM t", -1, &other, NULL) == SQLITE_OK,
				      "hardening: prepared ATTACH %d answers %d %s", i2, rc, sqlite3_errmsg(raw(db)));
				if (i2 == 0) {
					check(sl_set_limit(db, SL_LIMIT_ATTACHED, 0) == 1, "hardening: prepared ATTACH, limit 0");
				} else {
					check(sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 0) == 0, "hardening: prepared ATTACH, grant 0");
				}
				rc = sqlite3_step(st);
				s = val(db, "SELECT group_concat(name) FROM pragma_database_list");
				check(rc == SQLITE_AUTH && strcmp(s, "main") == 0, "hardening: prepared ATTACH %d steps %d, databases %s",
				      i2, rc, s);
				rc = sqlite3_step(other);
				check(rc == SQLITE_ROW && sqlite3_column_int(other, 0) == 1, "hardening: prepared SELECT %d steps %d", i2,
				      rc);
				sqlite3_finalize(st);
				sqlite3_finalize(other);
				st = other = NULL;
				/* back to the grant 1 and the limit 1 (both switches on) */
				check(sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 1) == 1 && sl_set_limit(db, SL_LIMIT_ATTACHED, -1) == 1,
				      "hardening: the grant 1 again");
			}
		}
		/* the limit can be lowered and raised again, never above the grant */
		check(sl_set_limit(db, SL_LIMIT_ATTACHED, 0) == 1, "hardening: ATTACHED lowered to 0");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH, "hardening: ATTACH under the grant 1 and the limit 0 answers %d", rc);
		check(sl_set_limit(db, SL_LIMIT_ATTACHED, 7) == 0 && sl_set_limit(db, SL_LIMIT_ATTACHED, -1) == 1,
		      "hardening: ATTACHED raised to the grant, not above");
		/* the switches without ATTACH_WRITE: an existing file attaches read-only, no new file */
		sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, 0);
		sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, 0);
		snprintf(sql, sizeof sql, "ATTACH '%s' AS n", path("new.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_CANTOPEN && access(path("new.db"), F_OK) != 0, "hardening: ATTACH new (read-only) answers %d",
		      rc);
		dput(&answers, rc);
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		check(ex(db, sql) == SQLITE_OK, "hardening: ATTACH existing (read-only) answers %s", sqlite3_errmsg(raw(db)));
		s = val(db, "SELECT max(x) FROM o.t");
		check(strcmp(s, "42") == 0, "hardening: o.t %s", s);
		rc = ex(db, "INSERT INTO o.t VALUES(2)");
		check(rc == SQLITE_READONLY, "hardening: a write into the attached file answers %d", rc);
		dput(&answers, rc);
		check(ex(db, "DETACH o") == SQLITE_OK, "hardening: DETACH");
		/* the grant taken back: everything off again; above 10 refused */
		check(sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 11) == SL_E_OPTION
		      && sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 0) == 0 && sl_set_limit(db, SL_LIMIT_ATTACHED, -1) == 0,
		      "hardening: the grant 0");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_AUTH, "hardening: ATTACH after the grant 0 answers %d", rc);
	}

	/* limits: clamped in 64 bits, never raised above the cap (CS-m13, CS-m9) */
	v = sl_set_limit(db, SL_LIMIT_LENGTH, (INT64_C(1) << 32) + 5);
	check(v == info.limitCaps[SL_LIMIT_LENGTH] && sl_set_limit(db, SL_LIMIT_LENGTH, -1) == info.limitCaps[SL_LIMIT_LENGTH],
	      "limits: 2^32 + 5 gives %lld", (long long)sl_set_limit(db, SL_LIMIT_LENGTH, -1));
	sl_set_limit(db, SL_LIMIT_LENGTH, 1000);
	check(sl_set_limit(db, SL_LIMIT_LENGTH, INT64_MAX) == 1000
	      && sl_set_limit(db, SL_LIMIT_LENGTH, -1) == info.limitCaps[SL_LIMIT_LENGTH], "limits: LENGTH round trip");
	check(sl_set_limit(db, SL_LIMIT_LIKE_PATTERN_LENGTH, 50000) == info.limitCaps[SL_LIMIT_LIKE_PATTERN_LENGTH]
	      && sl_set_limit(db, SL_LIMIT_LIKE_PATTERN_LENGTH, -1) == info.limitCaps[SL_LIMIT_LIKE_PATTERN_LENGTH],
	      "limits: LIKE_PATTERN_LENGTH raised");
	sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 10);
	check(sl_set_limit(db, SL_LIMIT_ATTACHED, 3) == 10 && sl_set_limit(db, SL_LIMIT_ATTACHED, 11) == 3
	      && sl_set_limit(db, SL_LIMIT_ATTACHED, 0) == 10, "limits: ATTACHED above 10");
	sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 0);
	check(sl_set_limit(db, SL_LIMIT_PARSER_DEPTH, 100) == 2500 && sl_set_limit(db, SL_LIMIT_PARSER_DEPTH, -1) == 100,
	      "limits: PARSER_DEPTH 100");
	sl_set_limit(db, SL_LIMIT_PARSER_DEPTH, 2500);
	check(sl_set_limit(db, SL_LIMIT_COUNT, 1) == SL_E_OPTION && sl_set_limit(db, -1, 1) == SL_E_OPTION,
	      "limits: index out of range");
	/* COMPOUND_SELECT 0 is SQLite's "no limit": the plugin sets 1 */
	check(sl_set_limit(db, SL_LIMIT_COMPOUND_SELECT, 0) == 500 && sl_set_limit(db, SL_LIMIT_COMPOUND_SELECT, -1) == 1
	      && sqlite3_limit(raw(db), SQLITE_LIMIT_COMPOUND_SELECT, -1) == 1, "limits: COMPOUND_SELECT 0 gives %d",
	      sqlite3_limit(raw(db), SQLITE_LIMIT_COMPOUND_SELECT, -1));
	rc = prepareCode(db, "SELECT 1 UNION SELECT 2");
	check(rc == SQLITE_ERROR, "limits: a UNION under COMPOUND_SELECT 1 answers %d", rc);
	dput(&answers, rc);
	sl_set_limit(db, SL_LIMIT_COMPOUND_SELECT, 500);
	/* COLUMN and TRIGGER_DEPTH: clamped to the platform's caps (C recursion) */
	check(sl_set_limit(db, SL_LIMIT_COLUMN, 2000) == info.limitCaps[SL_LIMIT_COLUMN]
	      && sl_set_limit(db, SL_LIMIT_COLUMN, -1) == info.limitCaps[SL_LIMIT_COLUMN]
	      && sl_set_limit(db, SL_LIMIT_TRIGGER_DEPTH, 1000) == info.limitCaps[SL_LIMIT_TRIGGER_DEPTH]
	      && sl_set_limit(db, SL_LIMIT_TRIGGER_DEPTH, -1) == info.limitCaps[SL_LIMIT_TRIGGER_DEPTH],
	      "limits: COLUMN and TRIGGER_DEPTH raised");
	check(sl_db_config(db, SL_CONFIG_FP_DIGITS, 3) == SL_E_OPTION && sl_db_config(db, SL_CONFIG_FP_DIGITS, 24) == SL_E_OPTION
	      && sl_db_config(db, SL_CONFIG_FP_DIGITS, 10) == 10 && sl_db_config(db, SL_CONFIG_FP_DIGITS, 17) == 17,
	      "db config: FP_DIGITS range");
	check(sl_db_config(db, SL_CONFIG_ENABLE_FKEY, 2) == SL_E_OPTION && sl_db_config(db, SL_CONFIG_COUNT, 0) == SL_E_OPTION
	      && sl_db_config(db, SL_CONFIG_ENABLE_FKEY, 1) == 1 && sl_db_config(db, SL_CONFIG_ENABLE_FKEY, -1) == 1,
	      "db config: switches");
	check(sl_db_config(db, SL_CONFIG_ENABLE_COMMENTS, -1) == 1, "db config: comments");

	/* pragmas the authorizer denies (CS-M13): the limits read back are unchanged */
	{
		static const char *const denied[] = {
			"PRAGMA hard_heap_limit=100000", "PRAGMA hard_heap_limit", "PRAGMA soft_heap_limit=1",
			"PRAGMA main.Hard_Heap_Limit=1", "PRAGMA mmap_size=268435456", "PRAGMA writable_schema=1",
			"PRAGMA MMAP_SIZE", "PRAGMA busy_timeout=3000", "PRAGMA main.busy_timeout(10)", "PRAGMA BUSY_TIMEOUT = 0",
			"PRAGMA temp_store_directory='sltest'", "PRAGMA temp_store_directory", "PRAGMA data_store_directory=''",
			"PRAGMA data_store_directory", NULL
		};
		sqlite3_int64 soft = sqlite3_soft_heap_limit64(-1);

		for (i = 0; denied[i] != NULL; i++) {
			rc = prepareCode(db, denied[i]);
			check(rc == SQLITE_AUTH, "pragmas: %s answers %d", denied[i], rc);
			dput(&answers, rc);
		}
		check(sqlite3_hard_heap_limit64(-1) == info.heapCap && sqlite3_soft_heap_limit64(-1) == soft,
		      "pragmas: the heap limits changed");
		check(sqlite3_temp_directory == NULL, "pragmas: the temporary directory is set");
		rc = prepareCode(db, "PRAGMA cache_size=100");
		check(rc == SQLITE_OK, "pragmas: cache_size answers %d", rc);
		{
			const char *b = val(db, "PRAGMA busy_timeout");

			check(strcmp(b, "0") == 0, "pragmas: reading busy_timeout answers %s", b);
			dstr(&answers, b);
		}
	}

	/* read-only */
	other = openFile("main.db", SL_OPEN_READONLY, NULL);
	check(isHandle(other), "open: read-only %lld", (long long)other);
	rc = ex(other, "INSERT INTO t VALUES(3)");
	check(rc == SQLITE_READONLY, "open: a write on a read-only connection answers %d", rc);
	dput(&answers, rc);
	sl_release(other);

	/* refused arguments and failed opens */
	check(sl_open(path("x.db"), SL_OPEN_CREATE, "unix-none") == SL_E_OPTION, "open: unix-none");
	check(sl_open(path("x.db"), SL_OPEN_CREATE, "nosuch") == SL_E_OPTION, "open: VFS nosuch");
	check(sl_open(path("x.db"), 32, NULL) == SL_E_OPTION, "open: flag 32");
	check(sl_open(path("x.db"), SL_OPEN_READONLY | SL_OPEN_CREATE, NULL) == SL_E_OPTION, "open: read-only + create");
	check(sl_open(NULL, 0, NULL) == SL_E_OPTION, "open: NULL path");
	h = sl_open(path("nodir/x.db"), SL_OPEN_CREATE, NULL);
	check(h == SQLITE_CANTOPEN, "open: a missing directory answers %lld", (long long)h);
	dput(&answers, h);
	h = sl_open(path("missing.db"), 0, NULL);
	check(h == SQLITE_CANTOPEN, "open: a missing file without create answers %lld", (long long)h);
	check(strcmp(sl_errstr(14), "unable to open database file") == 0 && sl_errstr(INT64_C(1) << 31) == NULL
	      && sl_errstr(-(INT64_C(1) << 31) - 1) == NULL, "errstr");
	{
		sl_error_t e;
		sl_conn_info_t ci;

		ex(db, "SELECT nocol FROM t");
		check(sl_last_error(db, &e) == 0 && e.code == SQLITE_ERROR && strcmp(e.message, "no such column: nocol") == 0
		      && e.offset == 7 && e.messageBytes == strlen(e.message), "last error: %d %s at %d", e.code, e.message,
		      e.offset);
		check(sl_connection_info(db, &ci) == 0 && ci.autocommit == 1 && ci.txnState == 0 && ci.readOnly == 0
		      && strstr(ci.filename, "main.db") != NULL && ci.live[SL_KIND_STATEMENT] == 0,
		      "connection info: %d %d %d %s", ci.autocommit, ci.txnState, ci.readOnly, ci.filename);
		check(sl_last_error(INT64_C(5), &e) == SL_E_KIND && sl_connection_info(0, &ci) == SL_E_KIND, "last error: kind");
	}

	/* unix-dotfile: every lock is exclusive, so two readers of one process exclude each other (K G6) */
	{
		int64_t a = openFile("main.db", 0, "unix-dotfile"), b = openFile("main.db", 0, "unix-dotfile");

		check(isHandle(a) && isHandle(b), "dotfile: opens %lld %lld", (long long)a, (long long)b);
		check(ex(a, "BEGIN; SELECT count(*) FROM t") == SQLITE_OK, "dotfile: a reads");
		s = val(b, "SELECT count(*) FROM t");
		check(strcmp(s, "E5") == 0, "dotfile: b reads while a reads: %s", s);
		dstr(&answers, s);
		check(ex(a, "COMMIT") == SQLITE_OK, "dotfile: a commits");
		s = val(b, "SELECT count(*) FROM t");
		check(strcmp(s, "1") == 0, "dotfile: b reads afterwards: %s", s);
		sl_release(a);
		sl_release(b);
	}
	sl_release(db);
}

static void
testUris(void)
{
	char uri[1400], sql[1500];
	int64_t h, db;
	int i, rc;
	static const struct { const char *query; int refused; } cases[] = {
		{ "?vfs=unix-none", 1 }, { "?nolock=1", 1 }, { "?nolock=yes", 1 }, { "?n%6flock=1", 1 },
		{ "?nolock=on", 1 }, { "?mode=rw&nolock=TRUE", 1 }, { "?vfs=unix-none&vfs=unix", 1 },
		{ "?vfs=unix-dotfile", 0 }, { "?vfs=unix-excl", 0 }, { "?immutable=1", 0 }, { "?nolock=0", 0 },
		{ "?nolock=off", 0 }, { "?nolock", 0 }, { "", 0 }, { "?x=1#nolock=1", 0 }, { "?vfs=unix", 0 }
	};

	/* the authorizer's parser against the cases */
	for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
		snprintf(uri, sizeof uri, "file:%s%s", path("u.db"), cases[i].query);
		check(sl_uri_refused(uri) == cases[i].refused, "uri parser: %s answers %d", cases[i].query,
		      sl_uri_refused(uri));
	}
	check(sl_uri_refused("file:x?vfs=unix%2dnone") == 1 && sl_uri_refused("file:x?vfs=unix%00-none") == 0
	      && sl_uri_refused("x.db?nolock=1") == 0 && sl_uri_refused("file:x?nolock=%31") == 1,
	      "uri parser: escapes");
	removeFile("u.db");
	db = openFile("u.db", SL_OPEN_CREATE, NULL);
	ex(db, "CREATE TABLE t(x)");
	sl_release(db);
	/* at open (CS-M12): the VFS and nolock read back from SQLite */
	for (i = 0; i < 4; i++) {
		static const char *const q[] = { "?vfs=unix-none", "?nolock=1", "?vfs=unix-dotfile", "?immutable=1" };

		snprintf(uri, sizeof uri, "file:%s%s", path("u.db"), q[i]);
		h = sl_open(uri, SL_OPEN_URI, NULL);
		check(i < 2 ? h == SL_BAD_VALUE : isHandle(h), "uri open: %s answers %lld", q[i], (long long)h);
		dput(&answers, i < 2 ? h : 1);
		if (isHandle(h)) {
			sl_release(h);
		}
	}
	/* in ATTACH, on a URI connection with ATTACHED 2 */
	snprintf(uri, sizeof uri, "file:%s", path("main.db"));
	db = sl_open(uri, SL_OPEN_URI, NULL);
	check(isHandle(db), "uri attach: open %lld", (long long)db);
	sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 2);
	for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
		if (strchr(cases[i].query, '#') != NULL || cases[i].query[0] == 0) {
			continue;
		}
		snprintf(sql, sizeof sql, "ATTACH 'file:%s%s' AS a", path("u.db"), cases[i].query);
		rc = ex(db, sql);
		check(cases[i].refused ? rc == SQLITE_AUTH : rc == SQLITE_OK, "uri attach: %s answers %d %s", cases[i].query,
		      rc, sqlite3_errmsg(raw(db)));
		dput(&answers, rc);
		ex(db, "DETACH a");
	}
	rc = prepareCode(db, "ATTACH ? AS a");
	check(rc == SQLITE_AUTH, "uri attach: a bound filename on a URI connection answers %d", rc);
	sl_release(db);
	db = openFile("main.db", 0, NULL);
	sl_db_config(db, SL_CONFIG_ALLOW_ATTACH, 2);
	rc = prepareCode(db, "ATTACH ? AS a");
	check(rc == SQLITE_OK, "uri attach: a bound filename without the URI flag answers %d", rc);
	sl_release(db);
}


/*** Handles (SPEC 3.3) ***/

static void
testHandles(void)
{
	int64_t a, b, c, d, e, hs[4];
	uint32_t nonce;
	int i, n;
	int64_t *many;

	a = memoryDb();
	check(sl_check(a, SL_KIND_CONNECTION) == 0, "handles: live");
	check(sl_check(a, SL_KIND_STATEMENT) == SL_E_KIND && sl_check(a, SL_KIND_SESSION) == SL_E_KIND,
	      "handles: wrong kind");
	check(sl_check(0, 0) == SL_E_KIND && sl_check(5, 0) == SL_E_KIND && sl_check(-1, 0) == SL_E_KIND
	      && sl_check(INT64_C(1) << 60, 0) == SL_E_KIND && sl_check(INT64_MAX, 0) == SL_E_KIND,
	      "handles: not a handle");
	check(sl_check((a & ~(INT64_C(7) << 57)) | INT64_C(5) << 57, 5) == SL_E_KIND, "handles: kind 5");
	check(sl_check(a ^ (INT64_C(1) << 20), SL_KIND_CONNECTION) == SL_E_NOTFOUND, "handles: other generation");
	check(sl_check(a ^ (INT64_C(1) << 40), SL_KIND_CONNECTION) == SL_E_NOTFOUND, "handles: other nonce");
	check(sl_check((a & ~INT64_C(0xFFFFF)) | 0xFFFFF, SL_KIND_CONNECTION) == SL_E_NOTFOUND, "handles: other index");
	for (i = 0; i < 10000; i++) {   /* forged handles: random bits under the mark */
		int64_t f = (INT64_C(1) << 56) | (int64_t)((uint64_t)rand() << 20 ^ (uint64_t)rand()) % (INT64_C(1) << 56);

		f &= ~(INT64_C(7) << 57);
		if (f != a) {
			check(sl_check(f, SL_KIND_CONNECTION) == SL_E_NOTFOUND, "handles: forged %llx found", (long long)f);
		}
	}
	check(sl_release(a) == 1 && sl_release(a) == 0 && sl_check(a, SL_KIND_CONNECTION) == SL_E_NOTFOUND,
	      "handles: release idempotent");
	check(sl_release(0) == 0 && sl_release(-5) == 0 && sl_release(INT64_MAX) == 0, "handles: release of a non-handle");

	/* FIFO reuse and TABLE_FULL at a lowered maximum: the table already has
	   its first 64 slots, so the maximum is the size */
	sl_release_all();
	sl_test_set_max_handles(sl_test_table_size());
	n = (int)sl_test_table_size();
	many = malloc((size_t)n * sizeof *many);
	for (i = 0; i < n; i++) {
		many[i] = memoryDb();
	}
	check(sl_open(":memory:", 0, NULL) == SL_TABLE_FULL, "handles: TABLE_FULL at %d", n);
	dput(&answers, sl_open(":memory:", 0, NULL));
	b = many[2];
	c = many[0];
	sl_release(b);
	sl_release(c);
	d = memoryDb();
	e = memoryDb();
	check((d & 0xFFFFF) == (b & 0xFFFFF) && (e & 0xFFFFF) == (c & 0xFFFFF), "handles: FIFO reuse");
	check(((d >> 20) & 0xFFFFF) == (((b >> 20) & 0xFFFFF) % 0xFFFFF) + 1 && sl_check(b, 0) == SL_E_NOTFOUND,
	      "handles: generation bumped");
	sl_release(d);
	sl_release(e);
	for (i = 3; i < n; i++) {
		sl_release(many[i]);
	}
	sl_release(many[1]);
	free(many);
	sl_test_set_max_handles(0);

	/* growth to 2,000 live connections (1,000 on wasm: a connection takes about
	   58 KB of the 64 MiB heap cap there, and the 1,120th open answers 7);
	   release-all picks a new nonce */
	many = malloc(LIVE * sizeof *many);
	for (i = 0; i < LIVE; i++) {
		many[i] = sl_open(":memory:", 0, NULL);
		if (!isHandle(many[i])) {
			check(0, "handles: open %d answers %lld", i, (long long)many[i]);
			break;
		}
	}
	check(sl_test_table_size() >= LIVE && stat1(SL_STAT_CONNECTIONS) == LIVE, "handles: %d live, table %u",
	      LIVE, sl_test_table_size());
	for (i = 0; i < LIVE; i += 97) {
		check(sl_check(many[i], SL_KIND_CONNECTION) == 0, "handles: %d not live after growth", i);
	}
	nonce = sl_test_nonce();
	for (i = 0; i < 4; i++) {
		hs[i] = many[i * (LIVE / 4)];
	}
	check(sl_release_all() == LIVE, "handles: release-all");
	check(sl_test_nonce() != nonce && sl_test_nonce() != 0, "handles: nonce %u then %u", nonce, sl_test_nonce());
	for (i = 0; i < 4; i++) {
		check(sl_check(hs[i], SL_KIND_CONNECTION) == SL_E_NOTFOUND, "handles: stale after release-all");
	}
	a = memoryDb();
	check(((a >> 40) & 0xFFFF) == sl_test_nonce(), "handles: the new nonce in a new handle");
	sl_release(a);
	free(many);
}


/*** The close cascade (SPEC 3.5) ***/

typedef struct {
	int64_t x, y, z, stmt, blob, backupIn, backupOut, session;
} Family;

/* X with a statement mid-SELECT, a blob, a backup into X (from Z), a backup
   out of X (into Y) and a session; raw objects adopted into the table */
static void
family(Family *f)
{
	sqlite3_stmt *st = NULL;
	sqlite3_blob *bl = NULL;
	sqlite3_backup *in, *out;
	sqlite3_session *se = NULL;

	f->x = memoryDb();
	f->y = memoryDb();
	f->z = memoryDb();
	ex(f->x, "CREATE TABLE t(id INTEGER PRIMARY KEY, x BLOB); INSERT INTO t VALUES(1, x'0102'),(2, x'03')");
	ex(f->z, "CREATE TABLE s(a)");
	in = sqlite3_backup_init(raw(f->x), "main", raw(f->z), "main");      /* before X has a read transaction */
	out = sqlite3_backup_init(raw(f->y), "main", raw(f->x), "main");
	check(in != NULL && out != NULL, "cascade: backups %s", sqlite3_errmsg(raw(f->x)));
	f->backupIn = sl_test_adopt(SL_KIND_BACKUP, in, f->x, f->z);
	f->backupOut = sl_test_adopt(SL_KIND_BACKUP, out, f->y, f->x);
	sqlite3session_create(raw(f->x), "main", &se);
	f->session = sl_test_adopt(SL_KIND_SESSION, se, f->x, 0);
	sqlite3_prepare_v3(raw(f->x), "SELECT id FROM t", -1, 0, &st, NULL);
	check(sqlite3_step(st) == SQLITE_ROW, "cascade: mid-SELECT");
	f->stmt = sl_test_adopt(SL_KIND_STATEMENT, st, f->x, 0);
	sqlite3_blob_open(raw(f->x), "main", "t", "x", 1, 0, &bl);
	f->blob = sl_test_adopt(SL_KIND_BLOB, bl, f->x, 0);
	check(isHandle(f->stmt) && isHandle(f->blob) && isHandle(f->backupIn) && isHandle(f->backupOut)
	      && isHandle(f->session), "cascade: adoptions");
}

static void
testCascade(void)
{
	Family f;
	sl_conn_info_t ci;
	uint64_t cascade0 = stat1(SL_STAT_CASCADE), fallbacks0 = stat1(SL_STAT_CLOSE_FALLBACKS), bugs0 = stat1(SL_STAT_BUGS);
	int perm[5] = { 0, 1, 2, 3, 4 }, count = 0, i;

	family(&f);
	check(sl_connection_info(f.x, &ci) == 0 && ci.live[SL_KIND_STATEMENT] == 1 && ci.live[SL_KIND_BLOB] == 1
	      && ci.live[SL_KIND_BACKUP] == 2 && ci.live[SL_KIND_SESSION] == 1, "cascade: live counts %u %u %u %u",
	      ci.live[1], ci.live[2], ci.live[3], ci.live[4]);
	check(sl_check(f.stmt, SL_KIND_STATEMENT) == 0 && sl_check(f.stmt, SL_KIND_BLOB) == SL_E_KIND, "cascade: kinds");
	check(sl_release(f.x) == 1, "cascade: release X");
	check(sl_check(f.stmt, SL_KIND_STATEMENT) == SL_E_NOTFOUND && sl_check(f.blob, SL_KIND_BLOB) == SL_E_NOTFOUND
	      && sl_check(f.backupIn, SL_KIND_BACKUP) == SL_E_NOTFOUND && sl_check(f.backupOut, SL_KIND_BACKUP) == SL_E_NOTFOUND
	      && sl_check(f.session, SL_KIND_SESSION) == SL_E_NOTFOUND, "cascade: children left");
	check(sl_connection_info(f.y, &ci) == 0 && ci.live[SL_KIND_BACKUP] == 0, "cascade: Y still counts a backup");
	check(stat1(SL_STAT_CASCADE) - cascade0 == 5 && stat1(SL_STAT_CLOSE_FALLBACKS) == fallbacks0
	      && stat1(SL_STAT_BUGS) == bugs0, "cascade: %llu closed, %llu fallbacks, %llu bugs",
	      (unsigned long long)(stat1(SL_STAT_CASCADE) - cascade0),
	      (unsigned long long)(stat1(SL_STAT_CLOSE_FALLBACKS) - fallbacks0),
	      (unsigned long long)(stat1(SL_STAT_BUGS) - bugs0));
	sl_release(f.y);
	sl_release(f.z);

	/* finalization in every order of the five releases: X, statement, blob, backup into X, session */
	for (;;) {
		int64_t hs[5];
		int xDone = 0;

		family(&f);
		hs[0] = f.x; hs[1] = f.stmt; hs[2] = f.blob; hs[3] = f.backupIn; hs[4] = f.session;
		for (i = 0; i < 5; i++) {
			int r = sl_release(hs[perm[i]]);

			check(r == (perm[i] == 0 || !xDone), "cascade order %d%d%d%d%d: release %d answers %d", perm[0], perm[1],
			      perm[2], perm[3], perm[4], perm[i], r);
			xDone |= perm[i] == 0;
		}
		check(sl_check(f.backupOut, SL_KIND_BACKUP) == SL_E_NOTFOUND, "cascade order: the backup out of X");
		sl_release(f.y);
		sl_release(f.z);
		count++;
		/* next permutation */
		for (i = 3; i >= 0 && perm[i] > perm[i + 1]; i--) {
		}
		if (i < 0) {
			break;
		}
		{
			int j = 4, k, t;

			while (perm[j] < perm[i]) {
				j--;
			}
			t = perm[i]; perm[i] = perm[j]; perm[j] = t;
			for (j = i + 1, k = 4; j < k; j++, k--) {
				t = perm[j]; perm[j] = perm[k]; perm[k] = t;
			}
		}
	}
	check(count == 120, "cascade: %d orders", count);
	check(stat1(SL_STAT_CLOSE_FALLBACKS) == fallbacks0 && stat1(SL_STAT_BUGS) == bugs0, "cascade orders: fallbacks or bugs");
	check(stat1(SL_STAT_CONNECTIONS) == 0 && stat1(SL_STAT_BACKUPS) == 0, "cascade: live objects left");
}


/*** Memory (SPEC 3.9) ***/

static void
testMemory(void)
{
	int64_t db = memoryDb(), prev;
	sl_info_t info;
	char sql[200];
	const char *v;
	int rc;

	sl_info(&info);
	check(sl_set_heap_limit(-1) == SL_E_OPTION, "memory: a negative heap limit");
	prev = sl_set_heap_limit(INT64_C(8) << 20);
	check(prev == info.heapCap, "memory: previous limit %lld", (long long)prev);
	ex(db, "CREATE TABLE t(x)");
	rc = ex(db, "INSERT INTO t VALUES(randomblob(20000000))");
	check(rc == SQLITE_NOMEM, "memory: a 20 MB insert under 8 MiB answers %d", rc);
	dput(&answers, rc);
	check(sqlite3_soft_heap_limit64(-1) == INT64_C(8) << 20, "memory: the soft limit is not the hard one");
	check(sl_set_heap_limit(0) == INT64_C(8) << 20 && sqlite3_hard_heap_limit64(-1) == info.heapCap,
	      "memory: 0 restores the cap");
	check(sqlite3_soft_heap_limit64(-1) == info.heapCap, "memory: the soft limit stays at %lld after a restore",
	      (long long)sqlite3_soft_heap_limit64(-1));
	check(sl_set_heap_limit(INT64_MAX) == info.heapCap && sqlite3_hard_heap_limit64(-1) == info.heapCap,
	      "memory: above the cap");
	snprintf(sql, sizeof sql, "SELECT length(randomblob(%lld))", (long long)info.limitCaps[SL_LIMIT_LENGTH] + 1);
	v = val(db, sql);
	check(strcmp(v, "E18") == 0, "memory: randomblob past LENGTH answers %s", v);
	dstr(&answers, v);
	v = val(db, "SELECT length(randomblob(1000))");
	check(strcmp(v, "1000") == 0, "memory: randomblob(1000) %s", v);
	sl_release(db);
}


/*** mmap compiled out, a file truncated under a cursor (CS-M6) ***/

static void
testMmap(void)
{
	int64_t db;
	sqlite3_stmt *st = NULL;
	int rc, rows = 0;

	removeFile("trunc.db");
	db = openFile("trunc.db", SL_OPEN_CREATE, NULL);
	check(ex(db, "PRAGMA cache_size=-64; CREATE TABLE t(x);"
	             "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<3000) "
	             "INSERT INTO t SELECT randomblob(1000) FROM c") == SQLITE_OK, "mmap: setup");
	rc = prepareCode(db, "PRAGMA mmap_size=268435456");
	check(rc == SQLITE_AUTH, "mmap: PRAGMA mmap_size answers %d", rc);
	sqlite3_prepare_v3(raw(db), "SELECT length(x) FROM t", -1, 0, &st, NULL);
	while (rows < 10 && sqlite3_step(st) == SQLITE_ROW) {
		rows++;
	}
	check(truncate(path("trunc.db"), 65536) == 0, "mmap: truncate");
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		rows++;
	}
	check((rc & 0xFF) == SQLITE_CORRUPT || (rc & 0xFF) == SQLITE_IOERR, "mmap: the truncated file answers %d after %d rows",
	      rc, rows);
	dput(&answers, rc & 0xFF);
	sqlite3_finalize(st);
	sl_release(db);
}


/*** UTF-8 (SPEC 3.11, CS-m11) ***/

/* an independent reference decoder: from the bits, then the rules
   (minimal length, no surrogate, <= 0x10FFFF) */
static size_t
refSequence(const uint8_t *p, size_t n, uint32_t *code)
{
	size_t len, i;
	uint32_t c;

	if (p[0] < 0x80) {
		*code = p[0];
		return 1;
	}
	if ((p[0] & 0xE0) == 0xC0) {
		len = 2, c = p[0] & 0x1Fu;
	} else if ((p[0] & 0xF0) == 0xE0) {
		len = 3, c = p[0] & 0x0Fu;
	} else if ((p[0] & 0xF8) == 0xF0) {
		len = 4, c = p[0] & 0x07u;
	} else {
		return 0;
	}
	if (n < len) {
		return 0;
	}
	for (i = 1; i < len; i++) {
		if ((p[i] & 0xC0) != 0x80) {
			return 0;
		}
		c = c << 6 | (p[i] & 0x3Fu);
	}
	if ((len == 2 && c < 0x80) || (len == 3 && c < 0x800) || (len == 4 && c < 0x10000) || c > 0x10FFFF
	    || (c >= 0xD800 && c <= 0xDFFF)) {
		return 0;
	}
	*code = c;
	return len;
}

/* decodes with the reference: code points into out, answers the count */
static size_t
refDecode(const uint8_t *p, size_t n, uint32_t *out, size_t *invalid)
{
	size_t i = 0, w = 0;
	uint32_t c = 0;

	*invalid = 0;
	while (i < n) {
		size_t k = refSequence(p + i, n - i, &c);

		if (k == 0) {
			c = 0xFFFD;
			k = 1;
			(*invalid)++;
		}
		out[w++] = c;
		i += k;
	}
	return w;
}

static Digest textDigest = { "text", 0, 0 };

static void
compareText(const uint8_t *p, size_t n)
{
	uint32_t ref[64], got[64];
	uint8_t lat[64];
	size_t invalid, chars = refDecode(p, n, ref, &invalid), i, firstBad = n;
	sl_utf8_scan_t s;
	int cls = sl_utf8_scan(p, n, &s), expected;
	uint32_t max = 0;

	for (i = 0; i < chars; i++) {
		if (ref[i] > max) {
			max = ref[i];
		}
	}
	expected = invalid ? SL_UTF8_INVALID : max < 0x80 ? SL_UTF8_ASCII : max <= 0xFF ? SL_UTF8_LATIN1 : SL_UTF8_WIDE;
	if (cls != expected || s.chars != chars || s.invalid != invalid) {
		check(0, "utf8: scan of %zu bytes: class %d/%d chars %zu/%zu invalid %zu/%zu", n, cls, expected, s.chars, chars,
		      s.invalid, invalid);
		return;
	}
	if (sl_utf8_decode_wide(p, n, got) != chars || memcmp(got, ref, chars * sizeof got[0]) != 0) {
		check(0, "utf8: decode_wide of %zu bytes", n);
		return;
	}
	if (cls <= SL_UTF8_LATIN1) {
		size_t w = sl_utf8_decode_latin1(p, n, lat);

		for (i = 0; i < w; i++) {
			if (lat[i] != ref[i]) {
				break;
			}
		}
		if (w != chars || i != w) {
			check(0, "utf8: decode_latin1 of %zu bytes", n);
			return;
		}
	}
	/* validate: the first byte the reference refuses */
	{
		size_t at = 0;
		uint32_t c;

		while (at < n) {
			size_t k = refSequence(p + at, n - at, &c);

			if (k == 0) {
				firstBad = at;
				break;
			}
			at += k;
		}
	}
	if (sl_utf8_validate(p, n) != firstBad || sl_utf8_count(p, n, 0, n) != chars) {
		check(0, "utf8: validate/count of %zu bytes", n);
		return;
	}
	checks++;
	dput(&textDigest, cls);
	dput(&textDigest, (int64_t)chars);
	dput(&textDigest, (int64_t)invalid);
}

static void
testText(void)
{
	uint8_t b[64];
	uint32_t w[64], back[64];
	uint8_t enc[256];
	int i, j, k;
	unsigned seed = 12345;

	/* every 1- and 2-byte string, every 3-byte string with a lead >= 0xE0, and the 4-byte leads */
	for (i = 0; i < 256; i++) {
		b[0] = (uint8_t)i;
		compareText(b, 1);
		for (j = 0; j < 256; j++) {
			b[1] = (uint8_t)j;
			compareText(b, 2);
			if (i >= 0xE0) {
				for (k = 0x70; k < 0xC8; k++) {
					b[2] = (uint8_t)k;
					compareText(b, 3);
				}
			}
			if (i >= 0xF0 && j >= 0x70 && j < 0xC8) {
				b[2] = 0x80;
				b[3] = 0xBF;
				compareText(b, 4);
				b[3] = 0x41;
				compareText(b, 4);
			}
		}
	}
	/* random strings biased towards UTF-8 bytes */
	for (i = 0; i < 300000; i++) {
		size_t n = (size_t)(1 + (seed = seed * 1103515245u + 12345u) % 24), m;
		static const uint8_t pool[] = { 'a', 0x00, 0x7F, 0x80, 0xBF, 0xC0, 0xC2, 0xC3, 0xDF, 0xE0, 0xE1, 0xED, 0xEF,
		                                0xF0, 0xF1, 0xF4, 0xF5, 0xFF, 0x90, 0x9F, 0xA0, 0x8F };

		for (m = 0; m < n; m++) {
			seed = seed * 1103515245u + 12345u;
			b[m] = (seed >> 16) % 3 == 0 ? (uint8_t)(seed >> 8) : pool[(seed >> 8) % sizeof pool];
		}
		compareText(b, n);
	}
	/* the named cases */
	{
		static const uint8_t bad[] = { 'a', 0xFF, 0xFE, 'b', 0xC3 };
		sl_utf8_scan_t s;
		uint32_t out[8];

		check(sl_utf8_scan(bad, 5, &s) == SL_UTF8_INVALID && s.chars == 5 && s.invalid == 3
		      && sl_utf8_decode_wide(bad, 5, out) == 5 && out[0] == 'a' && out[1] == 0xFFFD && out[2] == 0xFFFD
		      && out[3] == 'b' && out[4] == 0xFFFD, "utf8: a\\xff\\xfeb\\xc3");
		check(sl_utf8_scan((const uint8_t *)"\xED\xA0\x80", 3, &s) == SL_UTF8_INVALID && s.invalid == 3,
		      "utf8: ED A0 80 (char(55296))");
		check(sl_utf8_scan((const uint8_t *)"\xC0\x80", 2, &s) == SL_UTF8_INVALID && s.invalid == 2, "utf8: C0 80");
		check(sl_utf8_scan((const uint8_t *)"\xF4\x90\x80\x80", 4, &s) == SL_UTF8_INVALID && s.invalid == 4,
		      "utf8: F4 90 80 80");
		check(sl_utf8_scan((const uint8_t *)"\xF4\x8F\xBF\xBF", 4, &s) == SL_UTF8_WIDE && s.chars == 1, "utf8: U+10FFFF");
		check(sl_utf8_scan((const uint8_t *)"caf\xC3\xA9", 5, &s) == SL_UTF8_LATIN1 && s.chars == 4, "utf8: latin-1");
		check(sl_utf8_count((const uint8_t *)"a\xC3\xA9\xE2\x82\xACz", 7, 1, 3) == 1
		      && sl_utf8_count((const uint8_t *)"a\xC3\xA9\xE2\x82\xACz", 7, 0, 6) == 3
		      && sl_utf8_count((const uint8_t *)"a\xC3\xA9\xE2\x82\xACz", 7, 3, 4) == 1, "utf8: count");
	}
	/* SQLite's own invalid text (CS-m11) */
	{
		int64_t db = memoryDb();
		static const char *const q[] = { "SELECT char(55296)", "SELECT CAST(x'C080' AS TEXT)",
		                                 "SELECT CAST(x'F4908080' AS TEXT)" };
		static const size_t len[] = { 3, 2, 4 };

		for (i = 0; i < 3; i++) {
			sqlite3_stmt *st = NULL;
			sl_utf8_scan_t s;

			sqlite3_prepare_v3(raw(db), q[i], -1, 0, &st, NULL);
			sqlite3_step(st);
			check(sqlite3_column_type(st, 0) == SQLITE_TEXT && (size_t)sqlite3_column_bytes(st, 0) == len[i]
			      && sl_utf8_scan(sqlite3_column_text(st, 0), len[i], &s) == SL_UTF8_INVALID && s.invalid == len[i],
			      "utf8: %s is not valid", q[i]);
			sqlite3_finalize(st);
		}
		sl_release(db);
	}
	/* encoders against the decoders */
	for (i = 0; i < 256; i++) {
		b[i % 64] = (uint8_t)i;
		if (i % 64 == 63) {
			size_t n = sl_utf8_size_latin1(b, 64), m = sl_utf8_encode_latin1(b, 64, enc);
			uint8_t lat[64];

			check(n == m && sl_utf8_decode_latin1(enc, m, lat) == 64 && memcmp(lat, b, 64) == 0,
			      "utf8: latin-1 round trip at %d", i);
		}
	}
	for (i = 0; i < 20000; i++) {
		size_t n = (size_t)(1 + (seed = seed * 1103515245u + 12345u) % 32), m, bad = 99;
		int64_t size;

		for (m = 0; m < n; m++) {
			seed = seed * 1103515245u + 12345u;
			w[m] = (seed >> 8) % 4 == 0 ? (seed >> 8) % 0x80 : (seed >> 4) % 0x110000;
			if (w[m] >= 0xD800 && w[m] <= 0xDFFF) {
				w[m] = 0xE000;
			}
		}
		size = sl_utf8_size_wide(w, n, &bad);
		m = sl_utf8_encode_wide(w, n, enc);
		check(size == (int64_t)m && sl_utf8_validate(enc, m) == m && sl_utf8_decode_wide(enc, m, back) == n
		      && memcmp(back, w, n * sizeof w[0]) == 0, "utf8: wide round trip %d", i);
		if (failures > 20) {
			break;
		}
	}
	{
		size_t bad = 99;
		uint32_t s1[3] = { 'a', 0xD800, 'b' }, s2[2] = { 'a', 0x110000 };

		check(sl_utf8_size_wide(s1, 3, &bad) == -1 && bad == 1, "utf8: a surrogate is refused");
		check(sl_utf8_size_wide(s2, 2, &bad) == -1 && bad == 1, "utf8: 0x110000 is refused");
	}
}


/*** Statements (work package 3): a C sink, as the glue's but building text ***/

typedef struct {
	char *text;               /* the rows: values separated by '|', rows ended by ';' */
	size_t len, cap;
	uint32_t rows;
	int allocations;          /* values the glue would allocate: TEXT, BLOB, LargeInteger, boxed Float */
	int refuseAt;             /* the allocation to refuse (one shot; 0 none) */
	int sawEmptyText;
	int64_t lastInt;          /* sortedness check of the spilling ORDER BY */
	int sorted;
} Sink;

static void
sinkInit(Sink *k)
{
	memset(k, 0, sizeof *k);
	k->sorted = 1;
	k->lastInt = INT64_MIN;
}

static void
sinkFree(Sink *k)
{
	free(k->text);
	memset(k, 0, sizeof *k);
}

static void
put(Sink *k, const char *s, size_t n)
{
	if (k->len + n + 1 > k->cap) {
		k->cap = (k->len + n + 1) * 2 + 256;
		k->text = realloc(k->text, k->cap);
		if (k->text == NULL) {
			printf("out of memory\n");
			exit(2);
		}
	}
	memcpy(k->text + k->len, s, n);
	k->len += n;
	k->text[k->len] = 0;
}

static void
putEscaped(Sink *k, const uint8_t *p, size_t n)
{
	size_t i;
	char b[8];

	for (i = 0; i < n; i++) {
		if (p[i] < 0x20 || p[i] == '|' || p[i] == ';' || p[i] == '\\') {
			snprintf(b, sizeof b, "\\x%02x", p[i]);
			put(k, b, 4);
		} else {
			put(k, (const char *)p + i, 1);
		}
	}
}

static int
smallFloatTest(double d)
{
	uint64_t bits;
	uint32_t e;

	memcpy(&bits, &d, sizeof bits);
	e = (uint32_t)(bits >> 52) & 0x7FF;
	return (e >= 897 && e <= 1151) || (bits << 1) == 0 || (e == 896 && (bits & ((UINT64_C(1) << 52) - 1)) != 0);
}

static int
sinkRow(void *ctx, const sl_value *row, uint32_t ncols)
{
	Sink *k = ctx;
	size_t mark = k->len;
	uint32_t i;
	char b[64];

	for (i = 0; i < ncols; i++) {
		const sl_value *v = &row[i];
		int allocates = v->type == SL_TEXT || v->type == SL_BLOB
		                || (v->type == SL_INTEGER && (v->i < -(INT64_C(1) << 60) || v->i >= INT64_C(1) << 60))
		                || (v->type == SL_FLOAT && !smallFloatTest(v->d));

		if (allocates) {
			k->allocations++;
			if (k->refuseAt != 0 && k->allocations == k->refuseAt) {
				k->refuseAt = 0;
				k->len = mark;
				if (k->text != NULL) {
					k->text[mark] = 0;
				}
				return 1;
			}
		}
		if (i > 0) {
			put(k, "|", 1);
		}
		switch (v->type) {
		case SL_INTEGER:
			snprintf(b, sizeof b, "%lld", (long long)v->i);
			put(k, b, strlen(b));
			if (ncols == 1) {
				if (v->i < k->lastInt) {
					k->sorted = 0;
				}
				k->lastInt = v->i;
			}
			break;
		case SL_FLOAT:
			snprintf(b, sizeof b, "%.17g", v->d);
			put(k, b, strlen(b));
			break;
		case SL_TEXT:
			if (v->n == 0) {
				k->sawEmptyText = 1;
			}
			if (v->textClass < 0) {            /* raw mode */
				put(k, "raw:", 4);
				putEscaped(k, v->p, v->n);
			} else if (v->textClass == SL_UTF8_INVALID) {   /* decode with U+FFFD, re-encode */
				uint32_t *w = malloc((v->chars + 1) * sizeof *w);
				uint8_t *u = malloc(v->chars * 4 + 1);
				size_t m = sl_utf8_decode_wide(v->p, v->n, w);

				check(m == v->chars, "sink: %zu characters decoded, %zu announced", m, v->chars);
				m = sl_utf8_encode_wide(w, m, u);
				putEscaped(k, u, m);
				free(w);
				free(u);
			} else {
				putEscaped(k, v->p, v->n);
			}
			break;
		case SL_BLOB: {
			size_t j;

			put(k, "x'", 2);
			for (j = 0; j < v->n; j++) {
				snprintf(b, sizeof b, "%02X", ((const uint8_t *)v->p)[j]);
				put(k, b, 2);
			}
			put(k, "'", 1);
			break;
		}
		default:
			put(k, "NULL", 4);
			break;
		}
	}
	put(k, ";", 1);
	k->rows++;
	return 0;
}

static sl_limits
limits(uint32_t maxRows, uint64_t byteCap, uint32_t sliceMs, uint32_t timeoutMs)
{
	sl_limits l;

	memset(&l, 0, sizeof l);
	l.maxRows = maxRows;
	l.byteCap = byteCap;
	l.sliceMs = sliceMs;
	l.timeoutMs = timeoutMs;
	return l;
}

/* fetches until the statement is done or fails: the last answer; NEED_GC
   and SL_E_NOMEM are called again, as the glue and the VM do */
static int
drain(int64_t stmt, const sl_limits *lim, Sink *k, int *calls, sl_fetch_result *last)
{
	int rc = 0, n = 0;
	sl_fetch_result r;

	for (n = 0; n < 10000000; n++) {
		rc = sl_fetch(stmt, lim, sinkRow, k, &r);
		if (calls != NULL) {
			(*calls)++;
		}
		if (last != NULL) {
			*last = r;
		}
		if (rc != SQLITE_ROW && rc != SL_NEED_GC && rc != SL_E_NOMEM) {
			break;
		}
	}
	return rc;
}

/* prepares sql (one statement) on db: a handle, or 0 after a failed check */
static int64_t
prep(int64_t db, const char *sql)
{
	size_t tail;
	int64_t err;
	uint32_t info[8];
	int64_t h = sl_prepare(db, (const uint8_t *)sql, strlen(sql), 0, 0, 0, &tail, &err, info);

	check(isHandle(h), "prepare %.60s answers %lld", sql, (long long)h);
	return isHandle(h) ? h : 0;
}

/* runs sql through the engine: the rows as the sink writes them, or "E<code>" */
static const char *
q(int64_t db, const char *sql)
{
	static char out[8192];
	size_t tail;
	int64_t err;
	uint32_t info[8];
	int64_t h = sl_prepare(db, (const uint8_t *)sql, strlen(sql), 0, 0, 0, &tail, &err, info);
	sl_limits lim = limits(4096, 0, 0, 0);
	Sink k;
	int rc;

	if (!isHandle(h)) {
		snprintf(out, sizeof out, "E%lld", (long long)h);
		return out;
	}
	sinkInit(&k);
	rc = drain(h, &lim, &k, NULL, NULL);
	sl_release(h);
	if (rc != SQLITE_DONE) {
		snprintf(out, sizeof out, "E%d", rc);
	} else {
		snprintf(out, sizeof out, "%s", k.text != NULL ? k.text : "");
	}
	sinkFree(&k);
	return out;
}

static int
bindOne(int64_t stmt, int index, sl_value v, int kind, int *reason)
{
	return sl_bind(stmt, index, &v, kind, reason);
}

static sl_value
vInt(int64_t i)
{
	sl_value v;

	memset(&v, 0, sizeof v);
	v.type = SL_INTEGER;
	v.i = i;
	return v;
}

static sl_value
vFloat(double d)
{
	sl_value v;

	memset(&v, 0, sizeof v);
	v.type = SL_FLOAT;
	v.d = d;
	return v;
}

static sl_value
vText(const void *p, size_t n, int enc)
{
	sl_value v;

	memset(&v, 0, sizeof v);
	v.type = SL_TEXT;
	v.p = p;
	v.n = n;
	v.enc = enc;
	return v;
}

static sl_value
vBlob(const void *p, size_t n)
{
	sl_value v;

	memset(&v, 0, sizeof v);
	v.type = SL_BLOB;
	v.p = p;
	v.n = n;
	return v;
}

/* binds v as ?1 of stmt and fetches one row: the row's text, or "E<answer>" */
static const char *
bindAndRead(int64_t stmt, sl_value v, int kind, int *answer, int *reason)
{
	static char out[1024];
	sl_limits lim = limits(16, 0, 0, 0);
	Sink k;
	int rc;

	*answer = sl_bind_start(stmt, 1);
	if (*answer == 0) {
		*answer = sl_bind(stmt, 1, &v, kind, reason);
	}
	sinkInit(&k);
	rc = drain(stmt, &lim, &k, NULL, NULL);
	snprintf(out, sizeof out, rc == SQLITE_DONE ? "%s" : "E", k.text != NULL ? k.text : "");
	sinkFree(&k);
	return out;
}


/*** Prepare (SPEC 3.7, 3.10.5) ***/

/* walks a script from byte 0: the statements' rows; *count the statements */
static void
walk(int64_t db, const uint8_t *sql, size_t len, Sink *k, int *count, size_t *tails, int maxTails)
{
	size_t from = 0, tail;
	int64_t err, h;
	uint32_t info[8];
	int guard = 0;

	*count = 0;
	while (guard++ < 1000) {
		sl_limits lim = limits(256, 0, 0, 0);

		h = sl_prepare(db, sql, len, from, 0, 0, &tail, &err, info);
		if (h == 0) {
			if (tail == from || tail >= len) {       /* nothing more (CS-M14: tail == from at a NUL) */
				break;
			}
			from = tail;
			continue;
		}
		if (!isHandle(h)) {
			check(0, "walk: prepare at %zu answers %lld", from, (long long)h);
			break;
		}
		check(tail > from, "walk: the tail %zu does not advance past %zu", tail, from);
		drain(h, &lim, k, NULL, NULL);
		sl_release(h);
		if (*count < maxTails) {
			tails[*count] = tail;
		}
		(*count)++;
		from = tail;
	}
	check(guard < 1000, "walk: no end");
}

static void
testPrepare(void)
{
	int64_t db = memoryDb(), h, err;
	size_t tail, tails[8];
	uint32_t info[8];
	Sink k;
	int count;
	const char *s;
	sl_error_t e;

	ex(db, "CREATE TABLE t(i INTEGER, s TEXT); INSERT INTO t VALUES(1, 'a')");
	/* scripts walked by offset */
	sinkInit(&k);
	s = " ;; SELECT 1; SELECT 2 -- c";
	walk(db, (const uint8_t *)s, strlen(s), &k, &count, tails, 8);
	check(count == 2 && strcmp(k.text, "1;2;") == 0 && tails[0] == 13, "prepare: script %d statements, %s, tail %zu", count,
	      k.text, tails[0]);
	dput(&answers, count);
	dstr(&answers, k.text);
	sinkFree(&k);
	h = sl_prepare(db, (const uint8_t *)"-- only a comment", 17, 0, 0, 0, &tail, &err, info);
	check(h == 0 && tail == 17, "prepare: a comment answers %lld, tail %zu", (long long)h, tail);
	h = sl_prepare(db, (const uint8_t *)"  /* c */ ;", 11, 0, 0, 0, &tail, &err, info);
	check(h == 0, "prepare: a comment and a semicolon answer %lld", (long long)h);
	/* error offsets (U1 3.4), plus from */
	h = sl_prepare(db, (const uint8_t *)"SELECT 1 FROM t WHERE i = = 2", 29, 0, 0, 0, &tail, &err, info);
	check(h == SQLITE_ERROR && err == 26, "prepare: '= =' answers %lld at %lld", (long long)h, (long long)err);
	dput(&answers, err);
	h = sl_prepare(db, (const uint8_t *)"SELECT nocol FROM t", 19, 0, 0, 0, &tail, &err, info);
	check(h == SQLITE_ERROR && err == 7, "prepare: nocol answers %lld at %lld", (long long)h, (long long)err);
	h = sl_prepare(db, (const uint8_t *)"SELECT 1; SELECT nocol FROM t", 29, 10, 0, 0, &tail, &err, info);
	check(h == SQLITE_ERROR && err == 17 && tail == 29, "prepare: from 10 answers %lld at %lld", (long long)h,
	      (long long)err);
	dput(&answers, err);
	h = sl_prepare(db, (const uint8_t *)"SELECT \"nocol\" FROM t", 21, 0, 0, 0, &tail, &err, info);
	check(h == SQLITE_ERROR && sl_last_error(db, &e) == 0 && strstr(e.message, "single-quotes") != NULL,
	      "prepare: DQS=0 message %s", e.message);
	/* Latin-1 and WideString scripts: byte tails converted to characters */
	{
		static const uint8_t latin1[] = "SELECT 'caf\xe9'; SELECT 'na\xefve'";
		static const uint32_t wide[] = { 'S', 'E', 'L', 'E', 'C', 'T', ' ', '\'', 0x65E5, 0x672C, '\'', ';', ' ',
		                                 'S', 'E', 'L', 'E', 'C', 'T', ' ', '2' };
		uint8_t utf8[128];
		size_t n = sl_utf8_encode_latin1(latin1, sizeof latin1 - 1, utf8);

		sinkInit(&k);
		walk(db, utf8, n, &k, &count, tails, 8);
		check(count == 2 && sl_utf8_count(utf8, n, 0, tails[0]) == 14 && strcmp(k.text, "caf\xc3\xa9;na\xc3\xafve;") == 0,
		      "prepare: Latin-1 script %d %s", count, k.text);
		dstr(&answers, k.text);
		sinkFree(&k);
		n = sl_utf8_encode_wide(wide, sizeof wide / sizeof wide[0], utf8);
		sinkInit(&k);
		walk(db, utf8, n, &k, &count, tails, 8);
		check(count == 2 && sl_utf8_count(utf8, n, 0, tails[0]) == 12, "prepare: wide script %d tail %zu", count,
		      tails[0]);
		dstr(&answers, k.text);
		sinkFree(&k);
	}
	/* NUL (CS-M14): the tail stands still at the NUL, the walker stops */
	{
		static const uint8_t nul[] = "SELECT 1;\0SELECT 2";

		sinkInit(&k);
		walk(db, nul, sizeof nul - 1, &k, &count, tails, 8);
		check(count == 1 && tails[0] == 9 && strcmp(k.text, "1;") == 0, "prepare: NUL script %d", count);
		h = sl_prepare(db, nul, sizeof nul - 1, 9, 0, 0, &tail, &err, info);
		check(h == 0 && tail == 9, "prepare: at the NUL answers %lld tail %zu", (long long)h, tail);
		sinkFree(&k);
	}
	/* info words and misuse */
	h = sl_prepare(db, (const uint8_t *)"SELECT 1, 2", 11, 0, 0, 0, &tail, &err, info);
	check(isHandle(h) && info[2] == 2 && info[3] == 0 && info[4] == 1 && info[5] == 0, "prepare: info of SELECT");
	sl_release(h);
	h = sl_prepare(db, (const uint8_t *)"INSERT INTO t VALUES(?, ?)", 26, 0, SL_PREPARE_PERSISTENT, 0, &tail, &err, info);
	check(isHandle(h) && info[2] == 0 && info[3] == 2 && info[4] == 0, "prepare: info of INSERT");
	sl_release(h);
	h = sl_prepare(db, (const uint8_t *)"EXPLAIN QUERY PLAN SELECT 1", 27, 0, 0, 0, &tail, &err, info);
	check(isHandle(h) && info[5] == 2, "prepare: EXPLAIN QUERY PLAN %u", info[5]);
	sl_release(h);
	check(sl_prepare(db, (const uint8_t *)"SELECT 1", 8, 0, 8, 0, &tail, &err, info) == SL_E_OPTION, "prepare: flag 8");
	check(sl_prepare(db, (const uint8_t *)"SELECT 1", 8, 9, 0, 0, &tail, &err, info) == SL_E_RANGE, "prepare: from > len");
	check(sl_prepare(db ^ (INT64_C(1) << 20), (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info) == SL_E_NOTFOUND,
	      "prepare: stale connection");
	h = sl_prepare(db, (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info);
	check(sl_prepare(h, (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info) == SL_E_KIND, "prepare: a statement as db");
	check(sl_check(h, SL_KIND_STATEMENT) == 0 && sl_check(h, SL_KIND_CONNECTION) == SL_E_KIND, "prepare: kind");
	sl_release(h);
	/* statement info */
	h = prep(db, "SELECT i AS n, s, i + 1 FROM t WHERE i = ?1 OR s = :r OR s = @s OR s = $b OR i = ?");
	{
		sl_stmt_info_t si;
		size_t bytes;
		const char *t;
		char *x;
		int reason;

		check(sl_statement_info(h, &si) == 0 && si.columns == 3 && si.parameters == 5 && si.readOnly == 1 && si.busy == 0,
		      "info: %u columns %u parameters", si.columns, si.parameters);
		t = sl_statement_text(h, SL_STMT_COLUMN_NAME, 0, &bytes);
		check(t != NULL && strcmp(t, "n") == 0 && bytes == 1, "info: column name");
		t = sl_statement_text(h, SL_STMT_DECLTYPE, 0, &bytes);
		check(t != NULL && strcmp(t, "INTEGER") == 0, "info: declared type");
		check(sl_statement_text(h, SL_STMT_DECLTYPE, 2, &bytes) == NULL, "info: an expression has no type");
		check(sl_statement_text(h, SL_STMT_COLUMN_NAME, 3, &bytes) == NULL, "info: column 3");
		t = sl_statement_text(h, SL_STMT_PARAMETER_NAME, 1, &bytes);
		check(t != NULL && strcmp(t, "?1") == 0, "info: ?1");
		t = sl_statement_text(h, SL_STMT_PARAMETER_NAME, 3, &bytes);
		check(t != NULL && strcmp(t, "@s") == 0, "info: @s");
		check(sl_statement_text(h, SL_STMT_PARAMETER_NAME, 5, &bytes) == NULL, "info: anonymous ?");
		t = sl_statement_text(h, SL_STMT_SQL, 0, &bytes);
		check(t != NULL && strncmp(t, "SELECT i AS n", 13) == 0, "info: SQL");
		check(sl_bind_start(h, 5) == 0 && bindOne(h, 1, vInt(7), 0, &reason) == 0, "info: bind");
		x = sl_expanded_sql(h, &bytes);
		check(x != NULL && strstr(x, "i = 7") != NULL, "info: expanded %s", x != NULL ? x : "NULL");
		sl_free(x);
		check(sl_statement_columns(h) == 3, "info: columns");
	}
	sl_release(h);
	/* TABLE_FULL at a lowered maximum */
	{
		uint32_t size = sl_test_table_size();
		int64_t *hs = malloc((size + 1) * sizeof *hs);
		uint32_t n = 0;

		sl_test_set_max_handles(size);
		while (n <= size && isHandle(hs[n] = sl_prepare(db, (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info))) {
			n++;
		}
		check(n < size && hs[n] == SL_TABLE_FULL, "prepare: TABLE_FULL after %u answers %lld", n, (long long)hs[n]);
		dput(&answers, hs[n]);
		while (n > 0) {
			sl_release(hs[--n]);
		}
		free(hs);
		sl_test_set_max_handles(0);
	}
	sl_release(db);
}


/*** Binds (SPEC 3.12, CS-M5) ***/

static void
testBinds(void)
{
	int64_t db = memoryDb(), st, two;
	int answer, reason;
	const char *s;
	sl_info_t info;

	sl_info(&info);
	st = prep(db, "SELECT ?1, typeof(?1)");
	{
		static const int64_t ints[] = { INT64_MIN, INT64_MAX, (INT64_C(1) << 60) - 1, INT64_C(1) << 60, -(INT64_C(1) << 60),
		                                0, -1 };
		static const char *const texts[] = { "-9223372036854775808|integer;", "9223372036854775807|integer;",
		                                     "1152921504606846975|integer;", "1152921504606846976|integer;",
		                                     "-1152921504606846976|integer;", "0|integer;", "-1|integer;" };
		int i;

		for (i = 0; i < 7; i++) {
			s = bindAndRead(st, vInt(ints[i]), 0, &answer, &reason);
			check(answer == 0 && strcmp(s, texts[i]) == 0, "binds: %lld reads %s", (long long)ints[i], s);
			dstr(&answers, s);
		}
	}
	s = bindAndRead(st, vFloat((double)NAN), 0, &answer, &reason);
	check(answer == SL_BAD_VALUE && reason == 3 && strcmp(s, "NULL|null;") == 0, "binds: NaN answers %d reason %d, %s",
	      answer, reason, s);
	dput(&answers, answer);
	s = bindAndRead(st, vFloat(1.0 / 0.0), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "inf|real;") == 0, "binds: +Inf reads %s", s);
	s = bindAndRead(st, vFloat(-1.0 / 0.0), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "-inf|real;") == 0, "binds: -Inf reads %s", s);
	s = bindAndRead(st, vFloat(1.5), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "1.5|real;") == 0, "binds: 1.5 reads %s", s);
	{
		int64_t r = memoryDb(), ins, sel;
		Sink k;
		sl_limits lim = limits(16, 0, 0, 0);

		ex(r, "CREATE TABLE r(x REAL)");
		ins = prep(r, "INSERT INTO r VALUES(?1)");
		sl_bind_start(ins, 1);
		bindOne(ins, 1, vFloat(-0.0), 0, &reason);
		sinkInit(&k);
		check(drain(ins, &lim, &k, NULL, NULL) == SQLITE_DONE, "binds: -0.0 insert");
		sinkFree(&k);
		sel = prep(r, "SELECT x, typeof(x) FROM r");
		sinkInit(&k);
		drain(sel, &lim, &k, NULL, NULL);
		check(strcmp(k.text, "0|real;") == 0, "binds: -0.0 in a REAL column reads %s", k.text);
		dstr(&answers, k.text);
		sinkFree(&k);
		sl_release(r);
	}
	/* text: UTF-8 with a NUL, Latin-1, UTF-32 */
	sl_release(st);
	st = prep(db, "SELECT hex(?1), typeof(?1), length(CAST(?1 AS BLOB))");
	s = bindAndRead(st, vText("ab\0cd", 5, SL_ENC_UTF8), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "6162006364|text|5;") == 0, "binds: text with NUL reads %s", s);
	s = bindAndRead(st, vText("caf\xe9", 4, SL_ENC_LATIN1), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "636166C3A9|text|5;") == 0, "binds: Latin-1 reads %s", s);
	dstr(&answers, s);
	s = bindAndRead(st, vText("cafe", 4, SL_ENC_LATIN1), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "63616665|text|4;") == 0, "binds: ASCII reads %s", s);
	{
		static const uint32_t w[] = { 0x65E5, 0x672C, 0x1F600 }, sur[] = { 'a', 0xD800 }, big[] = { 0x110000 };

		s = bindAndRead(st, vText(w, 3, SL_ENC_UTF32), 0, &answer, &reason);
		check(answer == 0 && strcmp(s, "E697A5E69CACF09F9880|text|10;") == 0, "binds: UTF-32 reads %s", s);
		dstr(&answers, s);
		s = bindAndRead(st, vText(sur, 2, SL_ENC_UTF32), 0, &answer, &reason);
		check(answer == SL_BAD_VALUE && reason == 4, "binds: a surrogate answers %d reason %d", answer, reason);
		s = bindAndRead(st, vText(big, 1, SL_ENC_UTF32), 0, &answer, &reason);
		check(answer == SL_BAD_VALUE && reason == 4 && strcmp(s, "|null|NULL;") == 0, "binds: 0x110000 answers %d, %s",
		      answer, s);
		dput(&answers, answer);
		s = bindAndRead(st, vText(w, 0, SL_ENC_UTF32), 0, &answer, &reason);
		check(answer == 0 && strcmp(s, "|text|0;") == 0, "binds: empty UTF-32 reads %s", s);
	}
	/* ByteArrays: a BLOB, or UTF-8 TEXT after validation (kind 1) */
	s = bindAndRead(st, vBlob("\x00\xff", 2), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "00FF|blob|2;") == 0, "binds: blob reads %s", s);
	s = bindAndRead(st, vBlob(NULL, 0), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "|blob|0;") == 0, "binds: empty blob reads %s", s);
	s = bindAndRead(st, vBlob("\xc3\xa9", 2), 1, &answer, &reason);
	check(answer == 0 && strcmp(s, "C3A9|text|2;") == 0, "binds: kind 1 reads %s", s);
	s = bindAndRead(st, vBlob("a\xc3", 2), 1, &answer, &reason);
	check(answer == SL_BAD_UTF8 && reason == 5, "binds: invalid kind 1 answers %d reason %d", answer, reason);
	dput(&answers, answer);
	check(sl_bind_start(st, 1) == 0 && bindOne(st, 1, vInt(1), 1, &reason) == SL_E_OPTION
	      && bindOne(st, 1, vInt(1), 2, &reason) == SL_E_OPTION, "binds: kinds");
	{
		sl_value bad;

		memset(&bad, 0, sizeof bad);
		bad.type = SL_BAD;
		bad.i = 2;
		s = bindAndRead(st, bad, 0, &answer, &reason);
		check(answer == SL_BAD_VALUE && reason == 2, "binds: an integer outside int64 answers %d reason %d", answer, reason);
	}
	check(sl_bind_start(st, 2) == SL_E_OPTION, "binds: parameter count mismatch");
	sl_release(st);
	st = prep(db, "SELECT length(zeroblob(?1)), typeof(zeroblob(?1))");
	s = bindAndRead(st, vInt(1000), 0, &answer, &reason);
	check(answer == 0 && strcmp(s, "1000|blob;") == 0, "binds: zeroblob(?) reads %s", s);
	sl_release(st);
	/* nothing stays bound after a failure */
	two = prep(db, "SELECT ?1, ?2");
	check(sl_bind_start(two, 2) == 0 && bindOne(two, 1, vInt(5), 0, &reason) == 0
	      && bindOne(two, 2, vFloat((double)NAN), 0, &reason) == SL_BAD_VALUE, "binds: the second fails");
	{
		Sink k;
		sl_limits lim = limits(16, 0, 0, 0);

		sinkInit(&k);
		drain(two, &lim, &k, NULL, NULL);
		check(strcmp(k.text, "NULL|NULL;") == 0, "binds: after a failed bind %s", k.text);
		sinkFree(&k);
	}
	/* ownership (CS-M5): an owned buffer refused by SQLite is freed once (ASan) */
	{
		static const char latin[] = "\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9";
		static const uint32_t wide[20] = { 0x65E5, 0x65E5, 0x65E5, 0x65E5, 0x65E5, 0x65E5, 0x65E5, 0x65E5 };

		check(sl_bind_start(two, 2) == 0 && bindOne(two, 99, vText(latin, 20, SL_ENC_LATIN1), 0, &reason) == SQLITE_RANGE,
		      "ownership: index 99 answers 25");
		check(sl_bind_start(two, 2) == 0 && bindOne(two, 0, vText(wide, 20, SL_ENC_UTF32), 0, &reason) == SQLITE_RANGE,
		      "ownership: index 0 answers 25");
		sl_set_limit(db, SL_LIMIT_LENGTH, 10);     /* SQLite makes it 30, its SQLITE_MIN_LENGTH */
		check(sl_set_limit(db, SL_LIMIT_LENGTH, -1) == 30, "ownership: LENGTH 10 gives %lld",
		      (long long)sl_set_limit(db, SL_LIMIT_LENGTH, -1));
		check(sl_bind_start(two, 2) == 0 && bindOne(two, 1, vText(latin, 20, SL_ENC_LATIN1), 0, &reason) == SQLITE_TOOBIG,
		      "ownership: Latin-1 over LENGTH answers 18");
		check(sl_bind_start(two, 2) == 0 && bindOne(two, 1, vText(wide, 20, SL_ENC_UTF32), 0, &reason) == SQLITE_TOOBIG,
		      "ownership: UTF-32 over LENGTH answers 18");
		sl_bind_start(two, 2);
		answer = bindOne(two, 1, vText("0123456789012345678901234567890123456789", 40, SL_ENC_UTF8), 0, &reason);
		check(answer == SQLITE_TOOBIG, "ownership: UTF-8 over LENGTH answers %d", answer);
		dput(&answers, SQLITE_TOOBIG);
		sl_set_limit(db, SL_LIMIT_LENGTH, info.limitCaps[SL_LIMIT_LENGTH]);
	}
	sl_release(two);
	sl_release(db);
}


/*** Values (SPEC 3.11) ***/

static void
testValues(void)
{
	int64_t db = memoryDb(), st;
	Sink k;
	sl_limits lim = limits(16, 0, 0, 0);
	sl_fetch_result r;
	const char *s;
	int rc;
	uint64_t replaced0 = stat1(SL_STAT_UTF8_REPLACED);

	s = q(db, "SELECT 1, -1152921504606846976, 1152921504606846975, 1152921504606846976, 9223372036854775807,"
	          " -9223372036854775808, 9223372036854775807 + 1, typeof(9223372036854775807 + 1), 0.0 / 0.0");
	check(strcmp(s, "1|-1152921504606846976|1152921504606846975|1152921504606846976|9223372036854775807|"
	                "-9223372036854775808|9.2233720368547758e+18|real|NULL;") == 0, "values: integers %s", s);
	dstr(&answers, s);
	s = q(db, "SELECT 1.5, 1e300, 1e-300, 4.9406564584124654e-324, -0.0, 3.4e38, 1.2e-38");
	check(strcmp(s, FLOATS_EXPECTED) == 0, "values: floats %s", s);
	dstr(&answers, s);
	s = q(db, "SELECT CAST(x'6162006364' AS TEXT), x'', zeroblob(3), NULL, 'caf\xc3\xa9', '\xe6\x97\xa5'");
	check(strcmp(s, "ab\\x00cd|x''|x'000000'|NULL|caf\xc3\xa9|\xe6\x97\xa5;") == 0, "values: text and blobs %s", s);
	dstr(&answers, s);
	/* classes and character counts */
	st = prep(db, "SELECT 'abc', 'caf\xc3\xa9', '\xe6\x97\xa5\xe6\x9c\xac', CAST(x'61fffe62c3' AS TEXT)");
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SQLITE_DONE && r.rows == 1 && (r.flags & SL_FETCH_REPLACED) != 0
	      && strcmp(k.text, "abc|caf\xc3\xa9|\xe6\x97\xa5\xe6\x9c\xac|a\xef\xbf\xbd\xef\xbf\xbd" "b\xef\xbf\xbd;") == 0,
	      "values: replace mode answers %d flags %#x %s", rc, r.flags, k.text);
	check(stat1(SL_STAT_UTF8_REPLACED) - replaced0 == 3, "values: %llu bytes replaced",
	      (unsigned long long)(stat1(SL_STAT_UTF8_REPLACED) - replaced0));
	dstr(&answers, k.text);
	sinkFree(&k);
	sl_release(st);
	/* strict mode: -5 with the column, the rows before it valid, the statement reset */
	st = prep(db, "SELECT x, 'ok' FROM (SELECT 'a' AS x UNION ALL SELECT CAST(x'ff' AS TEXT) UNION ALL SELECT 'c')");
	lim.textMode = SL_TEXT_STRICT;
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SL_BAD_UTF8 && r.rows == 1 && r.utf8Column == 1 && (r.flags & SL_FETCH_RESET) != 0
	      && strcmp(k.text, "a|ok;") == 0, "values: strict answers %d after %u rows, column %u", rc, r.rows, r.utf8Column);
	dput(&answers, rc);
	sinkFree(&k);
	/* raw mode: bytes */
	lim.textMode = SL_TEXT_RAW;
	sinkInit(&k);
	rc = drain(st, &lim, &k, NULL, NULL);
	check(rc == SQLITE_DONE && strcmp(k.text, "raw:a|raw:ok;raw:\xff|raw:ok;raw:c|raw:ok;") == 0, "values: raw mode %s",
	      k.text);
	dstr(&answers, k.text);
	sinkFree(&k);
	lim.textMode = 3;
	check(sl_fetch(st, &lim, sinkRow, &k, &r) == SL_E_OPTION, "values: text mode 3");
	sl_release(st);
	sl_release(db);
}


/*** Batches, the pending row, DONE and BUSY (SPEC 3.7) ***/

static const char *batchSetup =
	"CREATE TABLE b(a INTEGER, b INTEGER, c REAL, d TEXT, e TEXT, f BLOB);"
	"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000) "
	"INSERT INTO b SELECT i, i + 2305843009213693952, i * 1e300, 'row' || i, char(233, 945 + i % 20), "
	"CASE WHEN i % 5 = 0 THEN NULL ELSE CAST(printf('%016d', i) AS BLOB) END FROM n";

static void
testBatches(void)
{
	int64_t db = memoryDb(), st;
	Sink ref, k;
	sl_limits lim;
	sl_fetch_result r;
	static const uint32_t rows[] = { 1, 16, 256, 4096 };
	static const uint64_t caps[] = { 1, 100, 10000, 0 };
	int i, j, rc, calls;
	uint32_t e0;

	check(ex(db, batchSetup) == SQLITE_OK, "batches: setup %s", sqlite3_errmsg(raw(db)));
	st = prep(db, "SELECT * FROM b ORDER BY a");
	lim = limits(4096, 0, 0, 0);
	sinkInit(&ref);
	check(drain(st, &lim, &ref, NULL, NULL) == SQLITE_DONE && ref.rows == 1000, "batches: reference %u rows", ref.rows);
	dstr(&answers, ref.text);
	for (i = 0; i < 4; i++) {
		for (j = 0; j < 4; j++) {
			calls = 0;
			lim = limits(rows[i], caps[j], 0, 0);
			sinkInit(&k);
			rc = drain(st, &lim, &k, &calls, &r);
			check(rc == SQLITE_DONE && k.len == ref.len && memcmp(k.text, ref.text, ref.len) == 0,
			      "batches: %u rows, cap %llu differ", rows[i], (unsigned long long)caps[j]);
			if (caps[j] == 1) {
				check(calls == 1001, "batches: cap 1 took %d calls", calls);     /* a row larger than the cap comes alone */
			}
			dput(&answers, calls);
			sinkFree(&k);
		}
	}
	/* DONE resets: the next fetch starts again; the execution counter moves, never 0 */
	lim = limits(10, 0, 0, 0);
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	e0 = r.execution;
	check(rc == SQLITE_ROW && r.rows == 10 && (r.flags & SL_FETCH_MAX_ROWS) != 0 && e0 != 0
	      && strncmp(k.text, ref.text, k.len) == 0, "batches: restart after DONE");
	sinkFree(&k);
	sl_reset(st, 0);
	sinkInit(&k);
	check(sl_fetch(st, &lim, sinkRow, &k, &r) == SQLITE_ROW && r.execution == e0 + 1, "batches: reset moves the execution");
	sinkFree(&k);
	sl_release(st);
	sinkFree(&ref);

	/* the sink refusing the n-th allocation of a 3-row x 6-column batch:
	   no row lost or duplicated, NEED_GC with k >= 1, SL_E_NOMEM with k = 0 */
	st = prep(db, "SELECT * FROM b ORDER BY a LIMIT 3");
	lim = limits(3, 0, 0, 0);
	sinkInit(&ref);
	drain(st, &lim, &ref, NULL, NULL);
	{
		int needGc = 0, noMemory = 0, n;

		for (n = 1; n <= 16; n++) {
			int guard = 0;

			sinkInit(&k);
			k.refuseAt = n;
			do {
				rc = sl_fetch(st, &lim, sinkRow, &k, &r);
				if (rc == SL_NEED_GC) {
					needGc++;
					check(r.rows >= 1 && (r.flags & SL_FETCH_PENDING) != 0, "pending: NEED_GC with %u rows", r.rows);
				} else if (rc == SL_E_NOMEM) {
					noMemory++;
				}
			} while (rc != SQLITE_DONE && guard++ < 20);
			check(rc == SQLITE_DONE && k.len == ref.len && strcmp(k.text, ref.text) == 0, "pending: refusing %d: %s", n,
			      k.text);
			sinkFree(&k);
		}
		check(needGc == 10 && noMemory == 5, "pending: %d NEED_GC, %d failures", needGc, noMemory);
		dput(&answers, needGc);
		dput(&answers, noMemory);
	}
	sinkFree(&ref);
	sl_release(st);
	sl_release(db);
}

/* a sink that has no C buffer for the row (the glue's answer when SQLite's
   heap refused one) */
static int
sinkNoBuffer(void *ctx, const sl_value *row, uint32_t ncols)
{
	(void)ctx;
	(void)row;
	(void)ncols;
	return SL_SINK_NO_BUFFER;
}

/* the byte estimate of one row of sql, read in textMode */
static uint64_t
estimate(int64_t db, const char *sql, uint32_t textMode)
{
	int64_t st = prep(db, sql);
	sl_limits lim = limits(1, 0, 0, 0);
	sl_fetch_result r;
	Sink k;
	int rc;

	lim.textMode = textMode;
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SQLITE_ROW && r.rows == 1, "estimate: %.40s answers %d", sql, rc);
	sinkFree(&k);
	sl_release(st);
	return r.bytes;
}

/* SPEC 3.9: buffers of the plugin's own that SQLite's heap refuses answer
   7 with the statement reset (never SL_E_NOMEM, which the image reads as
   object memory); the byte estimate is what the glue builds */
static void
testOwnBuffers(void)
{
	int64_t db = memoryDb(), st;
	sl_info_t info;
	sl_limits lim = limits(4, 0, 0, 0);
	sl_fetch_result r;
	Sink k;
	char *sql, *p;
	unsigned nulls = sl_test_null_conversions();
	uint32_t e0;
	int i, n, rc;

	/* the engine's row buffer: the widest row of the process (the COLUMN cap) */
	sl_info(&info);
	n = (int)info.limitCaps[SL_LIMIT_COLUMN];
	sql = malloc((size_t)n * 8 + 16);
	p = sql + sprintf(sql, "SELECT 1");
	for (i = 2; i <= n; i++) {
		p += sprintf(p, ", %d", i);
	}
	st = prep(db, sql);
	sinkInit(&k);
	sl_test_force_alloc_failure(1, 0);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	sl_test_force_alloc_failure(0, 0);
	e0 = r.execution;
	check(rc == SQLITE_NOMEM && r.rows == 0 && (r.flags & SL_FETCH_RESET) != 0 && (r.flags & SL_FETCH_PENDING) == 0
	      && sl_test_null_conversions() == nulls, "own buffers: no row buffer answers %d, flags %#x", rc, r.flags);
	dput(&answers, rc);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SQLITE_DONE && r.rows == 1 && k.text != NULL && strncmp(k.text, "1|2|3|", 6) == 0, "own buffers: then %d", rc);
	sinkFree(&k);

	/* the glue's buffer (its sink answers SL_SINK_NO_BUFFER): the same */
	rc = sl_fetch(st, &lim, sinkNoBuffer, NULL, &r);
	check(rc == SQLITE_NOMEM && r.rows == 0 && (r.flags & SL_FETCH_RESET) != 0 && (r.flags & SL_FETCH_ALLOCATION) == 0
	      && r.autocommitBefore == 1 && r.autocommitAfter == 1 && r.execution != e0,
	      "own buffers: the sink's NO_BUFFER answers %d, flags %#x", rc, r.flags);
	dput(&answers, rc);
	sl_release(st);
	free(sql);

	/* the estimate: UTF-8 bytes in raw mode; chars for ASCII and Latin-1;
	   4 bytes per character of a WideString (U+FFFD per invalid byte) */
	check(estimate(db, "SELECT printf('%.*c', 1000, 'a')", SL_TEXT_REPLACE) == 8 + 1000, "estimate: ASCII");
	check(estimate(db, "SELECT printf('%.*c', 1000, char(233))", SL_TEXT_REPLACE) == 8 + 1000, "estimate: Latin-1");
	check(estimate(db, "SELECT printf('%.*c', 1000, char(945))", SL_TEXT_REPLACE) == 8 + 4000, "estimate: wide");
	check(estimate(db, "SELECT printf('%.*c', 1000, char(945))", SL_TEXT_STRICT) == 8 + 4000, "estimate: wide, strict");
	check(estimate(db, "SELECT printf('%.*c', 1000, char(945))", SL_TEXT_RAW) == 8 + 2000, "estimate: raw");
	check(estimate(db, "SELECT CAST(unhex(printf('%.*c', 2000, '8')) AS TEXT)", SL_TEXT_REPLACE) == 8 + 4000,
	      "estimate: 1000 invalid bytes gives %llu",
	      (unsigned long long)estimate(db, "SELECT CAST(unhex(printf('%.*c', 2000, '8')) AS TEXT)", SL_TEXT_REPLACE));
	sl_release(db);
}

/* sql on db through the engine: the answer of one fetch call of up to 100 rows */
static int
fetchOnce(int64_t st, sl_fetch_result *r, Sink *k)
{
	sl_limits lim = limits(100, 0, 0, 0);

	return sl_fetch(st, &lim, sinkRow, k, r);
}

static void
testBusy(void)
{
	int64_t a, b, ins, sel, com, ret;
	sl_fetch_result r;
	Sink k;
	int rc;
	const char *s;

	/* rollback journal: a writer's BEGIN IMMEDIATE, the other's insert answers 5 at once, not reset */
	removeFile("busy.db");
	a = openFile("busy.db", SL_OPEN_CREATE, NULL);
	b = openFile("busy.db", 0, NULL);
	ex(a, "CREATE TABLE t(x)");
	ex(a, "BEGIN IMMEDIATE");
	ins = prep(b, "INSERT INTO t VALUES(1)");
	sinkInit(&k);
	rc = fetchOnce(ins, &r, &k);
	check(rc == SQLITE_BUSY && r.elapsedUs < 50000 && (r.flags & SL_FETCH_RESET) == 0 && (r.flags & SL_FETCH_BUSY_AFTER_ROWS) == 0,
	      "busy: insert answers %d in %llu us, flags %#x", rc, (unsigned long long)r.elapsedUs, r.flags);
	dput(&answers, rc);
	check(fetchOnce(ins, &r, &k) == SQLITE_BUSY, "busy: again");
	/* PRAGMA busy_timeout cannot replace the plugin's busy handler: still at once */
	rc = prepareCode(b, "PRAGMA busy_timeout = 3000");
	check(rc == SQLITE_AUTH, "busy: PRAGMA busy_timeout answers %d", rc);
	rc = fetchOnce(ins, &r, &k);
	check(rc == SQLITE_BUSY && r.elapsedUs < 50000, "busy: after the pragma %d in %llu us", rc,
	      (unsigned long long)r.elapsedUs);
	ex(a, "COMMIT");
	check(fetchOnce(ins, &r, &k) == SQLITE_DONE, "busy: after the commit");
	sl_release(ins);

	/* CS-M8 (a): INSERT ... RETURNING of 3 rows whose commit is busy: bit 8 */
	ex(b, "BEGIN; SELECT count(*) FROM t");
	ret = prep(a, "INSERT INTO t VALUES (1),(2),(3) RETURNING x");
	rc = fetchOnce(ret, &r, &k);
	check(rc == SQLITE_BUSY && r.rows == 3 && (r.flags & SL_FETCH_BUSY_AFTER_ROWS) != 0 && r.autocommitBefore == 1,
	      "busy: RETURNING answers %d after %u rows, flags %#x", rc, r.rows, r.flags);
	dput(&answers, rc);
	dput(&answers, r.rows);
	ex(b, "COMMIT");
	sl_release(ret);
	sinkFree(&k);

	/* CS-M8 (c): two deferred transactions that both read then write */
	ex(a, "BEGIN; SELECT count(*) FROM t");
	ex(b, "BEGIN; SELECT count(*) FROM t");
	ins = prep(b, "INSERT INTO t VALUES(9)");
	com = prep(b, "COMMIT");
	sel = prep(a, "INSERT INTO t VALUES(8)");
	sinkInit(&k);
	check(fetchOnce(ins, &r, &k) == SQLITE_DONE, "deadlock: b's insert");
	check(fetchOnce(sel, &r, &k) == SQLITE_BUSY && r.autocommitBefore == 0, "deadlock: a's insert");
	check(fetchOnce(com, &r, &k) == SQLITE_BUSY, "deadlock: b's commit");
	check(fetchOnce(sel, &r, &k) == SQLITE_BUSY, "deadlock: a's insert again");
	check(fetchOnce(com, &r, &k) == SQLITE_BUSY, "deadlock: b's commit again");
	sl_reset(sel, 0);         /* as transaction: does before its ROLLBACK */
	check(ex(a, "ROLLBACK") == SQLITE_OK, "deadlock: a's rollback");
	check(fetchOnce(com, &r, &k) == SQLITE_DONE && r.autocommitAfter == 1, "deadlock: b commits after a's rollback");
	s = q(a, "SELECT group_concat(x) FROM t");
	/* the RETURNING rows were rolled back when their statement was released after its busy commit */
	check(strcmp(s, "1,9;") == 0, "deadlock: rows %s", s);
	dstr(&answers, s);
	sinkFree(&k);
	sl_release(ins);
	sl_release(com);
	sl_release(sel);
	sl_release(a);
	sl_release(b);

	/* WAL: a reader keeps its snapshot during a write, sees the commit after; CS-M8 (b): 517 */
	removeFile("wal.db");
	a = openFile("wal.db", SL_OPEN_CREATE, NULL);
	b = openFile("wal.db", 0, NULL);
	s = q(a, "PRAGMA journal_mode=WAL");
	check(strcmp(s, "wal;") == 0, "wal: journal mode %s", s);
	ex(a, "CREATE TABLE t(x); INSERT INTO t VALUES(1)");
	ex(b, "BEGIN");
	s = q(b, "SELECT count(*) FROM t");
	check(strcmp(s, "1;") == 0, "wal: b reads %s", s);
	check(ex(a, "INSERT INTO t VALUES(2)") == SQLITE_OK, "wal: a writes during b's read");
	s = q(b, "SELECT count(*) FROM t");
	check(strcmp(s, "1;") == 0, "wal: b keeps its snapshot: %s", s);
	ins = prep(b, "INSERT INTO t VALUES(3)");
	sinkInit(&k);
	for (rc = 0; rc < 3; rc++) {
		int answer = fetchOnce(ins, &r, &k);

		check(answer == SQLITE_BUSY_SNAPSHOT, "wal: a write on a stale snapshot answers %d (try %d)", answer, rc + 1);
		dput(&answers, answer);
	}
	sinkFree(&k);
	sl_release(ins);
	ex(b, "ROLLBACK");
	s = q(b, "SELECT count(*) FROM t");
	check(strcmp(s, "2;") == 0, "wal: b reads the commit afterwards: %s", s);
	sl_release(a);
	sl_release(b);
}


/*** Review cases of revision 2 (CS-M2, CS-M3, CS-M7, CS-M9, CS-m5, CS-M1's refusal) ***/

static void
testColumnsChanged(void)
{
	int64_t a = memoryDb(), st, b;
	Sink k;
	sl_fetch_result r;
	sl_limits lim = limits(10, 0, 0, 0);
	int rc, i, reason;
	size_t bytes;
	const char *s;

	/* ALTER TABLE ADD COLUMN on the same connection, between prepare and the first step */
	ex(a, "CREATE TABLE t(a, b); INSERT INTO t VALUES(1, 2),(3, 4)");
	st = prep(a, "SELECT * FROM t");
	ex(a, "ALTER TABLE t ADD COLUMN c DEFAULT 'n'");
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SL_COLUMNS_CHANGED && r.rows == 0 && (r.flags & SL_FETCH_PENDING) != 0 && sl_statement_columns(st) == 3,
	      "columns: ADD COLUMN answers %d, %lld columns", rc, (long long)sl_statement_columns(st));
	dput(&answers, rc);
	rc = drain(st, &lim, &k, NULL, NULL);
	check(rc == SQLITE_DONE && strcmp(k.text, "1|2|n;3|4|n;") == 0, "columns: then %s", k.text);
	dstr(&answers, k.text);
	sinkFree(&k);
	/* RENAME COLUMN: same count, other names */
	ex(a, "ALTER TABLE t RENAME COLUMN a TO z");
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	s = sl_statement_text(st, SL_STMT_COLUMN_NAME, 0, &bytes);
	check(rc == SL_COLUMNS_CHANGED && s != NULL && strcmp(s, "z") == 0, "columns: RENAME answers %d, %s", rc, s);
	check(drain(st, &lim, &k, NULL, NULL) == SQLITE_DONE && k.rows == 2, "columns: rows after RENAME");
	sinkFree(&k);
	sl_release(st);
	/* a re-prepare with the same names and types (a LIKE pattern rebound) is not a change */
	ex(a, "CREATE TABLE l(a, b); INSERT INTO l VALUES(1, 'xa'),(2, 'ya'),(3, 'xya')");
	st = prep(a, "SELECT a FROM l WHERE b LIKE ?1 ORDER BY a");
	for (i = 0; i < 4; i++) {
		static const char *const pattern[] = { "x%", "y%", "xy%", "%a" };
		static const char *const expected[] = { "1;3;", "2;", "3;", "1;2;3;" };

		sl_bind_start(st, 1);
		bindOne(st, 1, vText(pattern[i], strlen(pattern[i]), SL_ENC_UTF8), 0, &reason);
		sinkInit(&k);
		rc = drain(st, &lim, &k, NULL, NULL);
		check(rc == SQLITE_DONE && strcmp(k.text, expected[i]) == 0, "columns: LIKE %s answers %d, %s", pattern[i], rc,
		      k.text);
		sinkFree(&k);
	}
	sl_release(st);
	sl_release(a);
	/* three columns added by another connection */
	removeFile("cc.db");
	a = openFile("cc.db", SL_OPEN_CREATE, NULL);
	b = openFile("cc.db", 0, NULL);
	ex(a, "CREATE TABLE t(a, b); INSERT INTO t VALUES(1, 2)");
	st = prep(a, "SELECT * FROM t");
	ex(b, "ALTER TABLE t ADD COLUMN c; ALTER TABLE t ADD COLUMN d; ALTER TABLE t ADD COLUMN e DEFAULT 5");
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SL_COLUMNS_CHANGED && r.rows == 0 && sl_statement_columns(st) == 5, "columns: other connection answers %d",
	      rc);
	rc = drain(st, &lim, &k, NULL, NULL);
	check(rc == SQLITE_DONE && strcmp(k.text, "1|2|NULL|NULL|5;") == 0, "columns: other connection then %s", k.text);
	sinkFree(&k);
	sl_release(st);
	sl_release(a);
	sl_release(b);
}

static void
testGrowthUnderDeadline(void)
{
	int64_t x = memoryDb(), y = memoryDb(), st, *many;
	Sink k;
	sl_fetch_result r;
	sl_limits lim = limits(100, 0, 0, 10000);
	int rc, i, n = 0;
	uint32_t size0 = sl_test_table_size();

	st = prep(x, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 200000) SELECT i FROM c");
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SQLITE_ROW && r.rows == 100, "growth: first batch");
	n = (int)size0 + 100 > 2000 ? (int)size0 + 100 : 2000;     /* enough to make the table grow */
	many = malloc((size_t)n * sizeof *many);
	for (i = 0; i < n; i++) {
		many[i] = prep(y, "SELECT 1");
	}
	check(sl_test_table_size() > size0, "growth: the table did not grow (%u)", sl_test_table_size());
	lim = limits(4096, 0, 1, 10000);
	rc = drain(st, &lim, &k, NULL, &r);
	check(rc == SQLITE_DONE && k.rows == 200000 && k.sorted, "growth: %u rows after the growth, answer %d", k.rows, rc);
	dput(&answers, k.rows);
	sinkFree(&k);
	for (i = 0; i < n; i++) {
		sl_release(many[i]);
	}
	free(many);
	sl_release(st);
	sl_release(x);
	sl_release(y);
}

static void
testNullText(void)
{
	int64_t db, st, prev;
	unsigned nulls;
	Sink k;
	sl_fetch_result r;
	sl_limits lim = limits(10, 0, 0, 0);
	int rc;

	removeFile("u16.db");
	db = openFile("u16.db", SL_OPEN_CREATE, NULL);
	check(ex(db, "PRAGMA encoding='UTF-16le'; CREATE TABLE t(a); INSERT INTO t VALUES('x');"
	             "INSERT INTO t VALUES(printf('%.*c', 12000000, 'x'))") == SQLITE_OK,
	      "null text: setup %s", sqlite3_errmsg(raw(db)));
	prev = sl_set_heap_limit(INT64_C(64) << 20);
	st = prep(db, "SELECT a, a, a FROM t ORDER BY rowid");
	sinkInit(&k);
	nulls = sl_test_null_conversions();
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(sl_test_null_conversions() == nulls + 1, "null text (CS-M7): the step failed, not the conversion");
	check(rc == SQLITE_NOMEM && r.rows == 1 && !k.sawEmptyText && strcmp(k.text, "x|x|x;") == 0
	      && (r.flags & SL_FETCH_RESET) != 0, "null text (CS-M7): answers %d after %u rows%s", rc, r.rows,
	      k.sawEmptyText ? ", an empty text delivered" : "");
	dput(&answers, rc);
	sinkFree(&k);
	sl_release(st);
	sl_set_heap_limit(prev);
	sl_release(db);
	removeFile("u16.db");
}

static void
testLostTransaction(void)
{
	int64_t db, st, prev;
	Sink k;
	sl_fetch_result r;
	sl_limits lim = limits(10, 0, 0, 0);
	int rc;
	const char *s;

	removeFile("lt.db");
	db = openFile("lt.db", SL_OPEN_CREATE, NULL);
	ex(db, "CREATE TABLE t(x)");
	/* a timeout inside BEGIN rolls back the whole transaction */
	ex(db, "BEGIN; INSERT INTO t VALUES(1)");
	st = prep(db, "INSERT INTO t WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 50000000) SELECT i FROM c");
	lim.timeoutMs = 20;
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SL_TIMEOUT && r.autocommitBefore == 0 && r.autocommitAfter == 1
	      && (r.flags & (SL_FETCH_DEADLINE | SL_FETCH_RESET)) == (SL_FETCH_DEADLINE | SL_FETCH_RESET) && r.callbacks > 0,
	      "lost (timeout): answers %d, autocommit %d -> %d, flags %#x", rc, r.autocommitBefore, r.autocommitAfter, r.flags);
	dput(&answers, rc);
	s = q(db, "SELECT count(*) FROM t");
	check(strcmp(s, "0;") == 0, "lost (timeout): %s rows", s);
	sl_release(st);
	lim.timeoutMs = 0;
	/* single-row NOMEM loses it, multi-row NOMEM keeps it */
	prev = sl_set_heap_limit(INT64_C(8) << 20);
	ex(db, "BEGIN; INSERT INTO t VALUES(1)");
	st = prep(db, "INSERT INTO t VALUES(randomblob(20000000))");
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SQLITE_NOMEM && r.autocommitBefore == 0 && r.autocommitAfter == 1, "lost (NOMEM, one row): %d, %d -> %d",
	      rc, r.autocommitBefore, r.autocommitAfter);
	sl_release(st);
	ex(db, "BEGIN; INSERT INTO t VALUES(1)");
	st = prep(db, "INSERT INTO t SELECT randomblob(20000000)");
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SQLITE_NOMEM && r.autocommitBefore == 0 && r.autocommitAfter == 0, "lost (NOMEM, SELECT): %d, %d -> %d",
	      rc, r.autocommitBefore, r.autocommitAfter);
	dput(&answers, r.autocommitAfter);
	sl_release(st);
	ex(db, "ROLLBACK");
	sl_set_heap_limit(prev);
	/* single-row FULL loses it */
	ex(db, "DELETE FROM t; VACUUM; PRAGMA max_page_count=60");
	ex(db, "BEGIN; INSERT INTO t VALUES(1)");
	st = prep(db, "INSERT INTO t VALUES(randomblob(400000))");
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check((rc & 0xFF) == SQLITE_FULL && r.autocommitBefore == 0 && r.autocommitAfter == 1, "lost (FULL): %d, %d -> %d", rc,
	      r.autocommitBefore, r.autocommitAfter);
	dput(&answers, rc);
	sl_release(st);
	sinkFree(&k);
	sl_release(db);
}

static void
testStaleAndBackupDestination(void)
{
	int64_t x = memoryDb(), z = memoryDb(), st, before, backup;
	Sink k;
	sl_fetch_result r;
	sl_limits lim = limits(1, 0, 0, 0);
	size_t tail;
	int64_t err;
	uint32_t info[8], e;
	int rc, reason;
	sqlite3_backup *raw0;

	ex(x, "CREATE TABLE t(a); INSERT INTO t VALUES(1),(2),(3)");
	/* a rebind between two fetches makes the cursor stale (CS-m5) */
	st = prep(x, "SELECT a FROM t WHERE a > ?1 ORDER BY a");
	sl_bind_start(st, 1);
	bindOne(st, 1, vInt(0), 0, &reason);
	sinkInit(&k);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	e = r.execution;
	check(rc == SQLITE_ROW && e != 0, "stale: first fetch");
	lim.execution = e;
	check(sl_fetch(st, &lim, sinkRow, &k, &r) == SQLITE_ROW, "stale: same execution");
	sl_bind_start(st, 1);
	bindOne(st, 1, vInt(1), 0, &reason);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SL_STALE_CURSOR && r.rows == 0 && k.rows == 2, "stale: after a rebind answers %d", rc);
	dput(&answers, rc);
	lim.execution = 0;
	check(sl_fetch(st, &lim, sinkRow, &k, &r) == SQLITE_ROW && strcmp(k.text, "1;2;2;") == 0, "stale: a new cursor %s",
	      k.text);
	sinkFree(&k);
	sl_release(st);
	/* the destination of a live backup refuses every statement call (CS-M1) */
	before = prep(x, "SELECT a FROM t");
	raw0 = sqlite3_backup_init(raw(x), "main", raw(z), "main");
	backup = sl_test_adopt(SL_KIND_BACKUP, raw0, x, z);
	check(isHandle(backup), "backup destination: adopt");
	check(sl_prepare(x, (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info) == SL_BACKUP_DESTINATION,
	      "backup destination: prepare");
	sinkInit(&k);
	check(sl_fetch(before, &lim, sinkRow, &k, &r) == SL_BACKUP_DESTINATION && k.rows == 0, "backup destination: fetch");
	check(sl_reset(before, 1) == SL_BACKUP_DESTINATION && sl_bind_start(before, 0) == SL_BACKUP_DESTINATION,
	      "backup destination: reset and bind");
	{
		int64_t onSource = sl_prepare(z, (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info);

		check(isHandle(onSource), "backup source: prepare answers %lld", (long long)onSource);
		sl_release(onSource);
	}
	sl_release(backup);
	check(sl_fetch(before, &lim, sinkRow, &k, &r) == SQLITE_ROW, "backup destination: after the backup");
	sinkFree(&k);
	sl_release(before);
	sl_release(x);
	sl_release(z);
	dput(&answers, SL_BACKUP_DESTINATION);
}


/*** Files and extensions through the engine ***/

static void
testFiles(void)
{
	/* DEFENSIVE refuses journal_mode=OFF: the mode stays delete */
	static const char *const modes[] = { "delete", "truncate", "persist", "memory", "wal", "off" };
	static const char *const answered[] = { "delete", "truncate", "persist", "memory", "wal", "delete" };
	int i;
	char name[64], sql[128];
	const char *s;
	int64_t db, st;
	Sink k;
	sl_limits lim;

	for (i = 0; i < 6; i++) {
		snprintf(name, sizeof name, "jm-%s.db", modes[i]);
		removeFile(name);
		db = openFile(name, SL_OPEN_CREATE, NULL);
		snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", modes[i]);
		s = q(db, sql);
		check(strncmp(s, answered[i], strlen(answered[i])) == 0, "files: journal mode %s answers %s", modes[i], s);
		dstr(&answers, s);
		check(strcmp(q(db, "CREATE TABLE t(x)"), "") == 0 && strcmp(q(db, "BEGIN"), "") == 0
		      && strcmp(q(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 100) INSERT INTO t SELECT i FROM c"), "") == 0
		      && strcmp(q(db, "COMMIT"), "") == 0, "files: %s writes", modes[i]);
		sl_release(db);
		db = openFile(name, 0, NULL);
		s = q(db, "PRAGMA integrity_check");
		check(strcmp(s, "ok;") == 0, "files: %s integrity %s", modes[i], s);
		s = q(db, "SELECT count(*), sum(x) FROM t");
		check(strcmp(s, "100|5050;") == 0, "files: %s rows %s", modes[i], s);
		dstr(&answers, s);
		sl_release(db);
	}
	/* a spilling ORDER BY with a 512 KiB cache, then VACUUM */
	removeFile("sort.db");
	db = openFile("sort.db", SL_OPEN_CREATE, NULL);
	q(db, "PRAGMA cache_size=-512");
	q(db, "CREATE TABLE s(x INTEGER, pad TEXT)");
	q(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 100000) "
	      "INSERT INTO s SELECT (i * 7919) % 100003, printf('%.40c', 'p') FROM c");
	st = prep(db, "SELECT x FROM s ORDER BY x");
	lim = limits(4096, 0, 0, 0);
	sinkInit(&k);
	check(drain(st, &lim, &k, NULL, NULL) == SQLITE_DONE && k.rows == 100000 && k.sorted, "files: spilling sort %u rows",
	      k.rows);
	sinkFree(&k);
	sl_release(st);
	s = q(db, "VACUUM");
	check(strcmp(s, "") == 0, "files: VACUUM %s", s);
	s = q(db, "PRAGMA integrity_check");
	check(strcmp(s, "ok;") == 0, "files: integrity after VACUUM %s", s);
	sl_release(db);
	removeFile("sort.db");
}

static void
testExtensions(void)
{
	int64_t db = memoryDb();
	const char *s;

	q(db, "CREATE VIRTUAL TABLE d USING fts5(body, tokenize='porter unicode61')");
	q(db, "INSERT INTO d VALUES('he was running home'),('she runs fast'),('a walk')");
	s = q(db, "SELECT rowid, highlight(d, 0, '[', ']') FROM d WHERE d MATCH 'run' ORDER BY rowid");
	check(strcmp(s, "1|he was [running] home;2|she [runs] fast;") == 0, "extensions: fts5 %s", s);
	dstr(&answers, s);
	s = q(db, "SELECT count(*) FROM d WHERE d MATCH 'run' AND bm25(d) < 0");
	check(strcmp(s, "2;") == 0, "extensions: bm25 %s", s);
	q(db, "CREATE VIRTUAL TABLE g USING fts5(body, tokenize='trigram')");
	q(db, "INSERT INTO g VALUES('Smalltalk is talking'),('nothing')");
	s = q(db, "SELECT body FROM g WHERE body LIKE '%talk%'");
	check(strcmp(s, "Smalltalk is talking;") == 0, "extensions: trigram %s", s);
	q(db, "CREATE VIRTUAL TABLE r USING rtree(id, x0, x1)");
	q(db, "INSERT INTO r VALUES(1, 0, 10),(2, 20, 30)");
	s = q(db, "SELECT id FROM r WHERE x1 >= 5 AND x0 <= 25 ORDER BY id");
	check(strcmp(s, "1;2;") == 0, "extensions: rtree %s", s);
	s = q(db, "SELECT sqrt(2), pi(), log10(100), mod(7, 3), json_extract('[1,{\"a\":2}]', '$[1].a')");
	check(strcmp(s, "1.4142135623730951|3.1415926535897931|2|1|2;") == 0, "extensions: math and json %s", s);
	dstr(&answers, s);
	sl_release(db);
	/* a UTF-16 database file made by this build reads */
	removeFile("u16f.db");
	db = openFile("u16f.db", SL_OPEN_CREATE, NULL);
	q(db, "PRAGMA encoding='UTF-16le'");
	q(db, "CREATE TABLE t(a)");
	q(db, "INSERT INTO t VALUES('h\xc3\xa9llo \xe6\x97\xa5\xe6\x9c\xac')");
	sl_release(db);
	db = openFile("u16f.db", SL_OPEN_READONLY, NULL);
	s = q(db, "SELECT a, length(a) FROM t");
	check(strcmp(s, "h\xc3\xa9llo \xe6\x97\xa5\xe6\x9c\xac|8;") == 0, "extensions: UTF-16 file %s", s);
	s = q(db, "PRAGMA encoding");
	check(strcmp(s, "UTF-16le;") == 0, "extensions: encoding %s", s);
	sl_release(db);
}


/* the tests' own generator: the same numbers on every platform (the digests) */
static uint32_t fseed = 20261203u;

static uint32_t
frand(uint32_t n)
{
	fseed = fseed * 1103515245u + 12345u;
	return (fseed >> 8) % n;
}

/*** Backups (SPEC 3.10.7, CS-M1, CS-m13) ***/

static void
testBackups(void)
{
	int64_t src, dst, other, b, before, blob, h;
	sl_backup_info bi;
	sl_bytes bytes;
	sl_fetch_result r;
	sl_apply_result ar;
	sl_limits lim = limits(16, 0, 0, 0);
	uint8_t policy[6] = { 0, 0, 0, 0, 0, 0 };
	size_t tail;
	int64_t err;
	uint32_t info[8];
	int rc, steps = 0;
	Sink k;
	char expected[256];
	const char *s;

	removeFile("bsrc.db");
	src = openFile("bsrc.db", SL_OPEN_CREATE, NULL);
	check(ex(src, "PRAGMA page_size=4096; CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);"
	              "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 2000)"
	              " INSERT INTO t SELECT i, CAST(printf('%.*c', 1500, char(65 + i % 26)) AS BLOB) FROM c") == SQLITE_OK,
	      "backup: setup");
	dst = memoryDb();
	other = memoryDb();
	ex(dst, "CREATE TABLE old(x); INSERT INTO old VALUES(1); CREATE TABLE bl(id INTEGER PRIMARY KEY, x BLOB);"
	        " INSERT INTO bl VALUES(1, x'00112233')");
	before = prep(dst, "SELECT count(*) FROM old");
	h = sl_session_create(dst, "main");          /* a session made before the backup */
	check(isHandle(h) && sl_session_attach(h, "old") == 0, "backup: a session of the destination");
	/* an open blob holds a read transaction: SQLite refuses a backup into its connection */
	blob = sl_blob_open(dst, "main", "bl", "x", 1, 1);
	check(sl_backup_init(dst, "main", src, "main") == SQLITE_ERROR, "backup: into a connection with an open blob");
	sl_release(blob);
	check(sl_backup_init(dst, "main", dst, "main") == SL_E_OPTION, "backup: dst = src refused");
	b = sl_backup_init(dst, "main", src, "main");
	check(isHandle(b), "backup: init answers %lld", (long long)b);
	/* CS-m13: 0 and 1025 pages refused, nothing copied */
	check(sl_backup_step(b, 0, &bi) == SL_E_OPTION && sl_backup_step(b, 1025, &bi) == SL_E_OPTION
	      && sl_backup_step(b, -1, &bi) == SL_E_OPTION, "backup: pages 0, 1025, -1 refused");
	rc = sl_backup_step(b, 100, &bi);
	steps++;
	check(rc == SQLITE_OK && bi.pageCount > 700 && bi.remaining == bi.pageCount - 100, "backup: first step %d, %lld of %lld",
	      rc, (long long)bi.remaining, (long long)bi.pageCount);
	/* CS-M1: the destination refuses everything that runs SQL or SQLite I/O */
	check(sl_prepare(dst, (const uint8_t *)"SELECT 1", 8, 0, 0, 0, &tail, &err, info) == SL_BACKUP_DESTINATION,
	      "backup destination: prepare");
	sinkInit(&k);
	check(sl_fetch(before, &lim, sinkRow, &k, &r) == SL_BACKUP_DESTINATION, "backup destination: a statement prepared before");
	check(sl_bind_start(before, 0) == SL_BACKUP_DESTINATION && sl_reset(before, 0) == SL_BACKUP_DESTINATION,
	      "backup destination: bind and reset");
	check(sl_blob_open(dst, "main", "bl", "x", 1, 0) == SL_BACKUP_DESTINATION, "backup destination: blob open");
	check(sl_serialize(dst, "main", &bytes) == SL_BACKUP_DESTINATION
	      && sl_deserialize(dst, "main", (const uint8_t *)"x", 1, 0) == SL_BACKUP_DESTINATION,
	      "backup destination: images");
	check(sl_session_create(dst, "main") == SL_BACKUP_DESTINATION && sl_session_attach(h, NULL) == SL_BACKUP_DESTINATION
	      && sl_session_changeset(h, 0, &bytes) == SL_BACKUP_DESTINATION, "backup destination: sessions");
	sl_release(h);
	check(sl_changeset_apply(dst, NULL, 0, NULL, 0, policy, 0, 0, NULL, NULL, &ar) == SL_BACKUP_DESTINATION,
	      "backup destination: apply");
	check(sl_backup_init(dst, "main", other, "main") == SL_BACKUP_DESTINATION
	      && sl_backup_init(other, "main", dst, "main") == SL_BACKUP_DESTINATION, "backup destination: a second backup");
	/* the source keeps working; its own writes are carried into the copy */
	s = q(src, "INSERT INTO t VALUES(5000, x'AB')");
	check(strcmp(s, "") == 0, "backup: a write through the source %s", s);
	do {
		rc = sl_backup_step(b, 100, &bi);
		steps++;
	} while (rc == SQLITE_OK && steps < 100);
	check(rc == SQLITE_DONE && bi.remaining == 0, "backup: answers %d after %d steps", rc, steps);
	dput(&answers, rc);
	snprintf(expected, sizeof expected, "%s",
	         q(src, "SELECT count(*), sum(length(v)), group_concat(hex(substr(v, 1, 2)), ',') FROM t WHERE id >= 1999"));
	s = q(dst, "SELECT count(*), sum(length(v)), group_concat(hex(substr(v, 1, 2)), ',') FROM t WHERE id >= 1999");
	check(strcmp(s, expected) == 0 && strcmp(s, "3|3001|5858,5959,AB;") == 0, "backup: after DONE %s (%s)", s,
	      expected);
	dstr(&answers, s);
	/* DONE ends the refusal before the release */
	rc = sl_fetch(before, &lim, sinkRow, &k, &r);
	check(rc != SL_BACKUP_DESTINATION, "backup: the earlier statement after DONE answers %d", rc);
	sinkFree(&k);
	/* the backup was finished at DONE: replacing the destination's schema
	   before the release is safe (WP6: sqlite3_backup_finish would have
	   rolled back the freed B-tree), and a later step answers DONE again */
	check(sl_serialize(dst, "main", &bytes) == 0, "backup: serialize the destination after DONE");
	check(sl_deserialize(dst, "main", bytes.p, bytes.n, 0) == 0, "backup: deserialize into the destination after DONE");
	sl_bytes_free(&bytes);
	rc = sl_backup_step(b, 10, &bi);
	check(rc == SQLITE_DONE && bi.remaining == 0 && bi.pageCount > 700, "backup: a step after DONE answers %d", rc);
	check(sl_release(b) == 1 && sl_release(b) == 0, "backup: release");
	h = sl_session_create(dst, "main");
	check(isHandle(h), "backup: a session on the destination afterwards");
	sl_release(h);
	sl_release(before);
	sl_release(other);
	sl_release(dst);
	sl_release(src);
	removeFile("bsrc.db");
}


/*** Blobs ***/

static void
testBlobs(void)
{
	int64_t db = memoryDb(), h, h2, ro, size;
	uint8_t buf[8];
	int code;
	const char *s;

	ex(db, "CREATE TABLE b(id INTEGER PRIMARY KEY, x BLOB, y TEXT);"
	       "INSERT INTO b VALUES(1, x'0011223344', 'a'), (2, zeroblob(100), 'b')");
	h = sl_blob_open(db, "main", "b", "x", 1, 1);
	check(isHandle(h), "blob: open %lld", (long long)h);
	check(sl_blob_info(h, 0, 0, &code, &size) == 0 && code == 0 && size == 5, "blob: 5 bytes");
	memset(buf, 0, sizeof buf);
	check(sl_blob_read(h, 0, buf, 5) == SQLITE_OK && memcmp(buf, "\x00\x11\x22\x33\x44", 5) == 0, "blob: read");
	check(sl_blob_write(h, 3, "\xAA\xBB", 2) == SQLITE_OK && sl_blob_read(h, 2, buf, 3) == SQLITE_OK
	      && memcmp(buf, "\x22\xAA\xBB", 3) == 0, "blob: write");
	check(sl_blob_write(h, 5, "\x01", 1) == SQLITE_ERROR && sl_blob_read(h, 0, buf, 6) == SQLITE_ERROR,
	      "blob: past the end answers 1");
	check(sl_blob_read(h, -1, buf, 1) == SL_E_RANGE && sl_blob_read(h, 0, buf, -1) == SL_E_RANGE
	      && sl_blob_read(h, INT64_C(2147483648), buf, 0) == SL_E_RANGE
	      && sl_blob_write(h, INT64_C(2147483647), buf, 1) == SL_E_RANGE
	      && sl_blob_read(h, 0, buf, INT64_C(4294967297)) == SL_E_RANGE, "blob: offsets past INT_MAX refused (CS-m13)");
	check(sl_blob_info(h, 1, 2, &code, &size) == 0 && code == 0 && size == 100, "blob: reopen on row 2");
	check(sl_blob_info(h, 1, 99, &code, &size) == 0 && code == SQLITE_ERROR, "blob: reopen on a missing row %d", code);
	sl_release(h);
	s = q(db, "SELECT hex(x) FROM b WHERE id = 1");
	check(strcmp(s, "001122AABB;") == 0, "blob: the row %s", s);
	dstr(&answers, s);
	check(sl_blob_open(db, "main", "b", "nocolumn", 1, 0) == SQLITE_ERROR && sl_blob_open(db, "main", "b", "x", 99, 0)
	      == SQLITE_ERROR, "blob: no such column, no such row");
	/* the row changed: 4, then release */
	h2 = sl_blob_open(db, "main", "b", "x", 1, 0);
	q(db, "UPDATE b SET y = 'z' WHERE id = 1");
	check(sl_blob_read(h2, 0, buf, 1) == SQLITE_ABORT, "blob: a changed row answers 4");
	check(sl_release(h2) == 1, "blob: release after 4");
	/* a read-only blob */
	ro = sl_blob_open(db, "main", "b", "x", 2, 0);
	check(sl_blob_write(ro, 0, "\x01", 1) == SQLITE_READONLY, "blob: read-only write answers 8");
	sl_release(ro);
	dput(&answers, SQLITE_ABORT);
	sl_release(db);
}


/*** Images: serialize and deserialize (SPEC 3.10.7, CS-M5) ***/

static void
testImages(void)
{
	int64_t a = memoryDb(), d = memoryDb(), e, ro, f;
	sl_bytes img, img2;
	uint8_t *copy;
	const char *s;
	char expected[512];
	int rc, n;

	ex(a, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT); WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1"
	      " FROM c WHERE i < 3000) INSERT INTO t SELECT i, 'value ' || i FROM c");
	snprintf(expected, sizeof expected, "%s", q(a, "SELECT count(*), sum(length(v)), max(v) FROM t"));
	rc = sl_serialize(a, "main", &img);
	check(rc == 0 && img.owned != NULL && img.n >= 4096 && img.n % 4096 == 0, "images: serialize %d (%zu bytes)", rc,
	      img.n);
	/* deserialize: ATTACH stays off, sqlite3_deserialize's own ATTACH passes the authorizer */
	rc = sl_deserialize(d, "main", img.p, img.n, 0);
	check(rc == 0, "images: deserialize answers %d", rc);
	s = q(d, "SELECT count(*), sum(length(v)), max(v) FROM t");
	check(strcmp(s, expected) == 0, "images: the copy %s", s);
	dstr(&answers, s);
	check(prepareCode(d, "ATTACH 'x.db' AS x") == SQLITE_AUTH, "images: ATTACH still refused");
	s = q(d, "INSERT INTO t VALUES(5000, 'more')");
	check(strcmp(s, "") == 0, "images: a deserialized database grows %s", s);
	/* a memdb database: the live buffer, no C copy */
	rc = sl_serialize(d, "main", &img2);
	check(rc == 0 && img2.owned == NULL && img2.n >= img.n, "images: NOCOPY path %d (owned %p)", rc, img2.owned);
	e = memoryDb();
	check(sl_deserialize(e, "main", img2.p, img2.n, 0) == 0, "images: deserialize of the live buffer");
	sl_bytes_free(&img2);
	s = q(e, "SELECT count(*) FROM t");
	check(strcmp(s, "3001;") == 0, "images: 3001 rows %s", s);
	/* read-only */
	ro = memoryDb();
	check(sl_deserialize(ro, "main", img.p, img.n, 1) == 0, "images: read-only deserialize");
	s = q(ro, "INSERT INTO t VALUES(6000, 'no')");
	check(strcmp(s, "E8") == 0, "images: a write into a read-only image %s", s);
	dstr(&answers, s);
	/* a corrupt image deserializes, its first query answers 11 */
	copy = malloc(img.n);
	memcpy(copy, img.p, img.n);
	memset(copy + 100, 0xFF, img.n - 100);
	f = memoryDb();
	check(sl_deserialize(f, "main", copy, img.n, 0) == 0, "images: a corrupt image deserializes");
	s = q(f, "SELECT count(*) FROM t");
	check(strcmp(s, "E11") == 0, "images: its first query %s", s);
	dstr(&answers, s);
	free(copy);
	/* schemas: temp and unknown ones answer 1 without calling SQLite */
	check(sl_deserialize(f, "nosuch", img.p, img.n, 0) == SQLITE_ERROR && sl_deserialize(f, "temp", img.p, img.n, 0)
	      == SQLITE_ERROR && sl_serialize(f, "nosuch", &img2) == SQLITE_ERROR, "images: unknown schemas");
	/* CS-M5: allocation failures at every point, one per call: no double free, no leak (ASan) */
	for (n = 1; n <= 12; n++) {
		int64_t g = memoryDb();

		sl_test_force_alloc_failure(n, 0);
		rc = sl_deserialize(g, "main", img.p, img.n, 0);
		sl_test_force_alloc_failure(0, 0);
		check(rc == 0 || rc == SQLITE_NOMEM, "images: deserialize with allocation %d failing answers %d", n, rc);
		sl_release(g);
	}
	{
		int64_t g = memoryDb(), prev = sl_set_heap_limit(1);

		rc = sl_deserialize(g, "main", img.p, img.n, 0);
		sl_set_heap_limit(prev);
		check(rc == SQLITE_NOMEM, "images: deserialize under a 1-byte heap limit answers %d", rc);
		sl_release(g);
	}
	/* an empty database serializes */
	{
		int64_t g = memoryDb();

		check(sl_serialize(g, "main", &img2) == 0, "images: an empty database");
		sl_bytes_free(&img2);
		sl_release(g);
	}
	sl_bytes_free(&img);
	sl_release(a);
	sl_release(d);
	sl_release(e);
	sl_release(ro);
	sl_release(f);
}


/*** Sessions and changesets (SPEC 3.10.8, 3.12) ***/

static void
valueText(Sink *k, const sl_value *v, int present)
{
	char b[64];

	if (!present) {
		put(k, "-", 1);
		return;
	}
	switch (v->type) {
	case SL_INTEGER: snprintf(b, sizeof b, "%lld", (long long)v->i); put(k, b, strlen(b)); break;
	case SL_FLOAT: snprintf(b, sizeof b, "%.17g", v->d); put(k, b, strlen(b)); break;
	case SL_TEXT: put(k, "'", 1); putEscaped(k, v->p, v->n); put(k, "'", 1); break;
	case SL_BLOB: {
		size_t j;

		put(k, "x", 1);
		for (j = 0; j < v->n; j++) {
			snprintf(b, sizeof b, "%02X", ((const uint8_t *)v->p)[j]);
			put(k, b, 2);
		}
		break;
	}
	default: put(k, "NULL", 4); break;
	}
}

typedef struct {
	Sink k;
	int calls, refuseAt;
} Decoded;

static int
decodeSink(void *ctx, const sl_change *ch)
{
	Decoded *d = ctx;
	uint32_t i;

	d->calls++;
	if (d->refuseAt != 0 && d->calls == d->refuseAt) {
		return 1;
	}
	put(&d->k, ch->table, ch->tableBytes);
	put(&d->k, ch->op == SL_OP_INSERT ? " I" : ch->op == SL_OP_UPDATE ? " U" : ch->op == SL_OP_DELETE ? " D" : " ?", 2);
	put(&d->k, ch->indirect ? "* " : " ", ch->indirect ? 2 : 1);
	for (i = 0; i < ch->ncols; i++) {
		if (i > 0) {
			put(&d->k, ",", 1);
		}
		valueText(&d->k, &ch->oldValues[i], (ch->present[i] & SL_VALUE_OLD) != 0);
		put(&d->k, ">", 1);
		valueText(&d->k, &ch->newValues[i], (ch->present[i] & SL_VALUE_NEW) != 0);
	}
	put(&d->k, ";", 1);
	return 0;
}

/* the decoded text of a changeset, or "E<code>" */
static const char *
decoded(const sl_bytes *b)
{
	static char out[4096];
	Decoded d;
	int rc;

	memset(&d, 0, sizeof d);
	sinkInit(&d.k);
	rc = sl_changeset_decode(b->p, b->n, decodeSink, &d);
	if (rc != 0) {
		snprintf(out, sizeof out, "E%d", rc);
	} else {
		snprintf(out, sizeof out, "%s", d.k.text != NULL ? d.k.text : "");
	}
	sinkFree(&d.k);
	return out;
}

typedef struct {
	int capacity, used, failAt;
	char entries[8][64];
} Log;

static int
logSink(void *ctx, int type, int op, const char *table, size_t tableBytes)
{
	Log *l = ctx;

	if (l->failAt != 0 && l->used + 1 == l->failAt) {
		return 2;
	}
	if (l->used >= l->capacity) {
		return 1;
	}
	snprintf(l->entries[l->used++], sizeof l->entries[0], "%d %d %.*s", type, op, (int)tableBytes, table);
	return 0;
}

static const char *const sessionStart =
	"CREATE TABLE t(id INTEGER PRIMARY KEY, a TEXT UNIQUE, b INT);"
	"INSERT INTO t VALUES(1, 'x', 10), (2, 'y', 20), (3, 'z', 30)";
static const char *const sessionChanges =
	"UPDATE t SET b = 11 WHERE id = 1; DELETE FROM t WHERE id = 2; INSERT INTO t VALUES(4, 'w', 40);"
	"INSERT INTO t VALUES(5, 'v', 50)";

/* applies cs to a new database made by setup with policy[type] = value: the answer, the rows, the log */
static int
applyCase(const sl_bytes *cs, const char *setup, int type, int value, char *rows, size_t size, Log *log,
          sl_apply_result *ar)
{
	int64_t b = memoryDb();
	uint8_t policy[6] = { 0, 2, 2, 2, 2, 2 };
	int rc;

	ex(b, setup);
	policy[type] = (uint8_t)value;
	memset(log, 0, sizeof *log);
	log->capacity = 8;
	rc = sl_changeset_apply(b, cs->p, cs->n, NULL, 0, policy, 0, 0, logSink, log, ar);
	snprintf(rows, size, "%s", q(b, "SELECT group_concat(id || a || b, ',') FROM (SELECT * FROM t ORDER BY id)"));
	sl_release(b);
	return rc;
}

static void
testSessions(void)
{
	int64_t a = memoryDb(), se, b, big;
	sl_session_info si;
	sl_bytes cs, ps, inv, cs2, comb, inputs[2];
	sl_apply_result ar;
	Log log;
	char rows[512], setup[512];
	const char *s;
	int rc, value;
	uint8_t policy[6] = { 0, 2, 2, 2, 2, 2 };

	ex(a, sessionStart);
	se = sl_session_create(a, "main");
	check(isHandle(se), "session: create %lld", (long long)se);
	check(sl_session_attach(se, NULL) == 0, "session: attach all");
	check(sl_session_config(se, -1, -1, &si) == 0 && si.enabled && !si.indirect && si.isEmpty, "session: empty");
	check(sl_session_config(se, 2, -1, &si) == SL_E_OPTION, "session: enable 2 refused");
	ex(a, sessionChanges);
	check(sl_session_config(se, -1, -1, &si) == 0 && !si.isEmpty && si.changesetSize > 0 && si.memoryUsed > 0,
	      "session: %lld bytes of changeset, %lld of memory", (long long)si.changesetSize, (long long)si.memoryUsed);
	check(sl_session_changeset(se, 0, &cs) == 0 && cs.n == (size_t)si.changesetSize, "session: the changeset %zu",
	      cs.n);
	s = decoded(&cs);
	/* an UPDATE carries the primary key and the changed columns only */
	check(strcmp(s, "t U 1>-,->-,10>11;t D 2>-,'y'>-,20>-;t I ->4,->'w',->40;t I ->5,->'v',->50;") == 0,
	      "session: decode %s", s);
	dstr(&answers, s);
	check(sl_session_changeset(se, 1, &ps) == 0 && ps.n > 0 && ps.n < cs.n, "session: the patchset");
	s = decoded(&ps);
	/* a patchset: no old values but the primary key */
	check(strcmp(s, "t U 1>-,->-,->11;t D 2>-,->-,->-;t I ->4,->'w',->40;t I ->5,->'v',->50;") == 0,
	      "session: decode the patchset %s", s);
	dstr(&answers, s);
	/* invert */
	check(sl_changeset_invert(cs.p, cs.n, &inv) == 0, "session: invert");
	s = decoded(&inv);
	check(strcmp(s, "t U 1>-,->-,11>10;t I ->2,->'y',->20;t D 4>-,'w'>-,40>-;t D 5>-,'v'>-,50>-;") == 0,
	      "session: the inverse %s", s);
	dstr(&answers, s);
	check(sl_changeset_invert(ps.p, ps.n, &cs2) == SQLITE_CORRUPT, "session: a patchset cannot be inverted");
	/* combine: the changeset and its inverse cancel out */
	inputs[0] = cs;
	inputs[1] = inv;
	check(sl_changeset_combine(inputs, 2, 0, &comb) == 0, "session: combine");
	s = decoded(&comb);
	check(strcmp(s, "") == 0, "session: a changeset and its inverse combine to nothing: %s", s);
	sl_bytes_free(&comb);
	check(sl_changeset_combine(inputs, 2, 1, &comb) == SQLITE_ERROR, "session: changesets as patchsets refused");
	inputs[1] = ps;
	check(sl_changeset_combine(inputs, 2, 0, &comb) == SQLITE_ERROR, "session: a patchset among changesets refused");
	/* more changes, then the combination of the two changesets */
	ex(a, "UPDATE t SET b = 12 WHERE id = 1; DELETE FROM t WHERE id = 3");
	check(sl_session_changeset(se, 0, &cs2) == 0, "session: the second changeset");
	inputs[0] = cs;
	inputs[1] = cs2;
	check(sl_changeset_combine(inputs, 2, 0, &comb) == 0, "session: combine two");
	s = decoded(&comb);
	check(strcmp(s, "t U 1>-,->-,10>12;t D 2>-,'y'>-,20>-;t D 3>-,'z'>-,30>-;t I ->4,->'w',->40;t I ->5,->'v',->50;")
	      == 0, "session: combined %s", s);
	dstr(&answers, s);
	sl_bytes_free(&comb);
	sl_bytes_free(&cs2);
	/* decode: the sink's refusal is SL_E_NOMEM and the call can be repeated; corrupt input answers a code */
	{
		Decoded d;
		uint8_t junk[64];
		int i, j, bad = 0;

		memset(&d, 0, sizeof d);
		sinkInit(&d.k);
		d.refuseAt = 2;
		check(sl_changeset_decode(cs.p, cs.n, decodeSink, &d) == SL_E_NOMEM, "session: decode refusal");
		sinkFree(&d.k);
		s = decoded(&cs);
		check(strncmp(s, "t U", 3) == 0, "session: decode after a refusal %s", s);
		for (i = 0; i < 2000; i++) {
			memcpy(junk, cs.p, cs.n < sizeof junk ? cs.n : sizeof junk);
			for (j = 0; j < 4; j++) {
				junk[frand(sizeof junk)] = (uint8_t)frand(256);
			}
			memset(&d, 0, sizeof d);
			sinkInit(&d.k);
			rc = sl_changeset_decode(junk, cs.n < sizeof junk ? cs.n : sizeof junk, decodeSink, &d);
			bad += rc != 0;
			sinkFree(&d.k);
		}
		check(bad > 0, "session: random damage never detected");
	}

	/* apply: every policy for every conflict type (REPLACE refused where SQLite calls it misuse) */
	snprintf(setup, sizeof setup, "%s;", sessionStart);
	rc = applyCase(&cs, setup, 1, 0, rows, sizeof rows, &log, &ar);
	check(rc == 0 && ar.conflicts == 0 && strcmp(rows, "1x11,3z30,4w40,5v50;") == 0, "apply: clean %d %s", rc, rows);
	dstr(&answers, rows);
	{
		static const struct {
			const char *extra;     /* run after sessionStart on the target */
			int type;
			const char *rows[3];   /* OMIT, REPLACE (NULL: refused), ABORT */
		} cases[] = {
			{ "UPDATE t SET b = 99 WHERE id = 1", SL_CONFLICT_DATA,
			  { "1x99,3z30,4w40,5v50;", "1x11,3z30,4w40,5v50;", "1x99,2y20,3z30;" } },
			{ "DELETE FROM t WHERE id = 2", SL_CONFLICT_NOTFOUND,
			  { "1x11,3z30,4w40,5v50;", NULL, "1x10,3z30;" } },
			{ "INSERT INTO t VALUES(4, 'q', 0)", SL_CONFLICT_CONFLICT,
			  { "1x11,3z30,4q0,5v50;", "1x11,3z30,4w40,5v50;", "1x10,2y20,3z30,4q0;" } },
			{ "INSERT INTO t VALUES(6, 'v', 0)", SL_CONFLICT_CONSTRAINT,
			  { "1x11,3z30,4w40,6v0;", NULL, "1x10,2y20,3z30,6v0;" } },
		};
		size_t i;

		for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
			snprintf(setup, sizeof setup, "%s; %s", sessionStart, cases[i].extra);
			for (value = 0; value < 3; value++) {
				rc = applyCase(&cs, setup, cases[i].type, value, rows, sizeof rows, &log, &ar);
				if (cases[i].rows[value] == NULL) {
					check(rc == SL_E_OPTION, "apply: REPLACE for type %d answers %d", cases[i].type, rc);
					continue;
				}
				check(rc == (value == SL_POLICY_ABORT ? SQLITE_ABORT : 0) && ar.conflicts >= 1 && log.used >= 1
				      && log.entries[0][0] == (char)('0' + cases[i].type) && strcmp(rows, cases[i].rows[value]) == 0,
				      "apply: type %d policy %d answers %d, %llu conflicts, log '%s', rows %s", cases[i].type, value, rc,
				      (unsigned long long)ar.conflicts, log.used ? log.entries[0] : "", rows);
				dstr(&answers, rows);
				dstr(&answers, log.used ? log.entries[0] : "");
			}
		}
	}
	/* FOREIGN_KEY: one conflict before the commit; OMIT commits, ABORT rolls back */
	{
		int64_t fa = memoryDb(), fse;
		sl_bytes fcs;

		ex(fa, "CREATE TABLE parent(id INTEGER PRIMARY KEY); CREATE TABLE child(id INTEGER PRIMARY KEY,"
		       " p INTEGER REFERENCES parent(id)); INSERT INTO parent VALUES(7)");
		fse = sl_session_create(fa, "main");
		sl_session_attach(fse, "child");
		ex(fa, "INSERT INTO child VALUES(1, 7)");
		sl_session_changeset(fse, 0, &fcs);
		for (value = 0; value < 3; value++) {
			int64_t fb = memoryDb();
			uint8_t pol[6] = { 0, 2, 2, 2, 2, 2 };

			ex(fb, "PRAGMA foreign_keys = ON; CREATE TABLE parent(id INTEGER PRIMARY KEY); CREATE TABLE child("
			       "id INTEGER PRIMARY KEY, p INTEGER REFERENCES parent(id))");
			pol[SL_CONFLICT_FOREIGN_KEY] = (uint8_t)value;
			memset(&log, 0, sizeof log);
			log.capacity = 8;
			rc = sl_changeset_apply(fb, fcs.p, fcs.n, NULL, 0, pol, 0, 0, logSink, &log, &ar);
			s = q(fb, "SELECT count(*) FROM child");
			if (value == SL_POLICY_REPLACE) {
				check(rc == SL_E_OPTION, "apply: REPLACE for FOREIGN_KEY answers %d", rc);
			} else {
				/* ABORT of a FOREIGN_KEY conflict answers SQLITE_CONSTRAINT, not SQLITE_ABORT */
				check(rc == (value == SL_POLICY_ABORT ? SQLITE_CONSTRAINT : 0) && ar.conflicts == 1
				      && strcmp(log.entries[0], "5 0 ") == 0 && strcmp(s, value == SL_POLICY_OMIT ? "1;" : "0;") == 0,
				      "apply: FOREIGN_KEY policy %d answers %d, log '%s', %s rows", value, rc, log.entries[0], s);
			}
			dput(&answers, rc);
			sl_release(fb);
		}
		sl_bytes_free(&fcs);
		sl_release(fse);
		sl_release(fa);
	}
	/* the log is bounded by its room; a failed allocation stops the logging only */
	{
		int64_t la = memoryDb(), lse, lb;
		sl_bytes lcs;

		ex(la, "CREATE TABLE t(id INTEGER PRIMARY KEY, v)");
		lse = sl_session_create(la, "main");
		sl_session_attach(lse, NULL);
		ex(la, "INSERT INTO t VALUES(1, 1), (2, 2), (3, 3), (4, 4), (5, 5)");
		sl_session_changeset(lse, 0, &lcs);
		lb = memoryDb();
		ex(lb, "CREATE TABLE t(id INTEGER PRIMARY KEY, v); INSERT INTO t VALUES(1, 0), (2, 0), (3, 0), (4, 0), (5, 0)");
		memset(&log, 0, sizeof log);
		log.capacity = 2;
		policy[SL_CONFLICT_CONFLICT] = SL_POLICY_OMIT;
		rc = sl_changeset_apply(lb, lcs.p, lcs.n, NULL, 0, policy, 0, 0, logSink, &log, &ar);
		check(rc == 0 && ar.conflicts == 5 && ar.logged == 2 && log.used == 2 && (ar.flags & SL_APPLIED_LOG_FULL) != 0,
		      "apply: log full: %d, %llu conflicts, %llu logged, flags %#x", rc, (unsigned long long)ar.conflicts,
		      (unsigned long long)ar.logged, ar.flags);
		memset(&log, 0, sizeof log);
		log.capacity = 8;
		log.failAt = 2;
		policy[SL_CONFLICT_CONFLICT] = SL_POLICY_REPLACE;
		rc = sl_changeset_apply(lb, lcs.p, lcs.n, NULL, 0, policy, 0, 0, logSink, &log, &ar);
		s = q(lb, "SELECT sum(v) FROM t");
		check(rc == 0 && ar.conflicts == 5 && ar.logged == 1 && (ar.flags & SL_APPLIED_LOG_NOMEM) != 0
		      && strcmp(s, "15;") == 0, "apply: a failed log entry: %d, %llu logged, flags %#x, sum %s", rc,
		      (unsigned long long)ar.logged, ar.flags, s);
		/* the table filter: other names apply nothing, the name (any case) applies */
		{
			static const char *const other[] = { "other" }, *const mine[] = { "T" };
			int64_t lc = memoryDb();

			ex(lc, "CREATE TABLE t(id INTEGER PRIMARY KEY, v)");
			rc = sl_changeset_apply(lc, lcs.p, lcs.n, other, 1, policy, 0, 0, NULL, NULL, &ar);
			s = q(lc, "SELECT count(*) FROM t");
			check(rc == 0 && strcmp(s, "0;") == 0, "apply: filtered out %s", s);
			rc = sl_changeset_apply(lc, lcs.p, lcs.n, mine, 1, policy, 0, 0, NULL, NULL, &ar);
			s = q(lc, "SELECT count(*) FROM t");
			check(rc == 0 && strcmp(s, "5;") == 0, "apply: filtered in %s", s);
			/* INVERT undoes it */
			rc = sl_changeset_apply(lc, lcs.p, lcs.n, NULL, 0, policy, SL_APPLY_INVERT, 0, NULL, NULL, &ar);
			s = q(lc, "SELECT count(*) FROM t");
			check(rc == 0 && strcmp(s, "0;") == 0, "apply: INVERT %s", s);
			check(sl_changeset_apply(lc, lcs.p, lcs.n, NULL, 0, policy, 16, 0, NULL, NULL, &ar) == SL_E_OPTION,
			      "apply: an unknown flag refused");
			sl_release(lc);
		}
		sl_bytes_free(&lcs);
		sl_release(lb);
		sl_release(lse);
		sl_release(la);
	}
	/* 200,000 inserts (K G3): applied, and cut by a timeout leaving nothing */
	big = memoryDb();
	ex(big, "CREATE TABLE big(id INTEGER PRIMARY KEY, v TEXT)");
	{
		int64_t bse = sl_session_create(big, "main"), target;
		sl_bytes bcs;

		sl_session_attach(bse, NULL);
		check(ex(big, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 200000)"
		              " INSERT INTO big SELECT i, 'value ' || i FROM c") == SQLITE_OK, "apply: 200,000 inserts");
		rc = sl_session_changeset(bse, 0, &bcs);
		check(rc == 0 && bcs.n > 3000000, "apply: a changeset of %zu bytes (%d)", bcs.n, rc);
		sl_release(bse);
		printf("-- session: 200,000 inserts give a changeset of %zu bytes\n", bcs.n);
		target = memoryDb();
		ex(target, "CREATE TABLE big(id INTEGER PRIMARY KEY, v TEXT)");
		rc = sl_changeset_apply(target, bcs.p, bcs.n, NULL, 0, policy, 0, 5, NULL, NULL, &ar);
		s = q(target, "SELECT count(*) FROM big");
		check(rc == SL_TIMEOUT && strcmp(s, "0;") == 0 && ar.autocommitBefore == 1 && ar.autocommitAfter == 1
		      && (ar.flags & SL_APPLIED_DEADLINE) != 0, "apply: cut by a 5 ms timeout: %d, %s rows, autocommit %d -> %d",
		      rc, s, ar.autocommitBefore, ar.autocommitAfter);
		dput(&answers, rc);
		dstr(&answers, s);
		printf("-- session: the apply cut at 5 ms after %.1f ms\n", (double)ar.elapsedUs / 1000.0);
		rc = sl_changeset_apply(target, bcs.p, bcs.n, NULL, 0, policy, 0, 0, NULL, NULL, &ar);
		s = q(target, "SELECT count(*), sum(length(v)) FROM big");
		check(rc == 0 && strcmp(s, "200000|2288895;") == 0, "apply: 200,000 rows %d %s", rc, s);
		dstr(&answers, s);
		printf("-- session: the full apply took %.1f ms\n", (double)ar.elapsedUs / 1000.0);
		sl_bytes_free(&bcs);
		sl_release(target);
	}
	sl_release(big);
	/* the session is a child of its connection */
	b = memoryDb();
	{
		int64_t bse = sl_session_create(b, "main");

		check(sl_release(b) == 1 && sl_check(bse, SL_KIND_SESSION) == SL_E_NOTFOUND, "session: closed with its connection");
	}
	sl_bytes_free(&cs);
	sl_bytes_free(&ps);
	sl_bytes_free(&inv);
	sl_release(se);
	sl_release(a);
}


/*** The close cascade with children made by the engine itself ***/

static void
testCascadeEngine(void)
{
	int64_t x = memoryDb(), y = memoryDb(), st, blob, se, bk;
	uint64_t cascade0 = stat1(SL_STAT_CASCADE), bugs0 = stat1(SL_STAT_BUGS), fallbacks0 = stat1(SL_STAT_CLOSE_FALLBACKS);
	sl_limits lim = limits(1, 0, 0, 0);
	sl_fetch_result r;
	sl_backup_info bi;
	Sink k;

	ex(x, "CREATE TABLE t(id INTEGER PRIMARY KEY, x BLOB); INSERT INTO t VALUES(1, x'0102'), (2, x'03')");
	st = prep(x, "SELECT id FROM t");
	sinkInit(&k);
	check(sl_fetch(st, &lim, sinkRow, &k, &r) == SQLITE_ROW, "cascade (engine): mid-SELECT");
	sinkFree(&k);
	blob = sl_blob_open(x, "main", "t", "x", 1, 0);
	se = sl_session_create(x, "main");
	bk = sl_backup_init(y, "main", x, "main");          /* x is the source */
	check(isHandle(blob) && isHandle(se) && isHandle(bk) && sl_backup_step(bk, 1, &bi) == SQLITE_OK,
	      "cascade (engine): children");
	check(sl_release(x) == 1, "cascade (engine): release X");
	check(sl_check(st, SL_KIND_STATEMENT) == SL_E_NOTFOUND && sl_check(blob, SL_KIND_BLOB) == SL_E_NOTFOUND
	      && sl_check(se, SL_KIND_SESSION) == SL_E_NOTFOUND && sl_check(bk, SL_KIND_BACKUP) == SL_E_NOTFOUND,
	      "cascade (engine): children left");
	check(stat1(SL_STAT_CASCADE) - cascade0 == 4 && stat1(SL_STAT_BUGS) == bugs0
	      && stat1(SL_STAT_CLOSE_FALLBACKS) == fallbacks0, "cascade (engine): %llu closed",
	      (unsigned long long)(stat1(SL_STAT_CASCADE) - cascade0));
	/* Y, the destination, is free again */
	check(strcmp(q(y, "SELECT 1"), "1;") == 0, "cascade (engine): the destination after its source closed");
	sl_release(y);
}


/*** instr and replace (SPEC 3.15, CS-M10): the plugin's against SQLite's ***/

typedef struct {
	int type;                 /* SQLITE_NULL, _INTEGER, _FLOAT, _TEXT, _BLOB */
	uint8_t b[160];
	int n;
	int64_t i;
	double d;
} FArg;

/* a random argument; with a needle, the haystack is built from copies of it */
static void
randomArg(FArg *a, const FArg *needle, int maxLength)
{
	static const uint8_t pool[] = { 'a', 'b', 'a', 'b', 0xC3, 0xA9, 0x80, 0x00, 0xE6, 0x97, 0xA5, 0xFF, 0xBF };
	uint32_t t = frand(100);
	int target = (int)frand((uint32_t)maxLength + 1);

	memset(a, 0, sizeof *a);
	a->type = t < 4 ? SQLITE_NULL : t < 8 ? SQLITE_INTEGER : t < 11 ? SQLITE_FLOAT : t < 75 ? SQLITE_TEXT : SQLITE_BLOB;
	if (a->type == SQLITE_INTEGER) {
		a->i = (int64_t)frand(2000) - 100;
		return;
	}
	if (a->type == SQLITE_FLOAT) {
		a->d = (double)frand(1000) / 8.0;
		return;
	}
	while (a->n < target) {
		if (needle != NULL && needle->n > 0 && frand(3) == 0) {
			int k = frand(4) == 0 ? (int)frand((uint32_t)needle->n) + 1 : needle->n;   /* sometimes a prefix */

			if (a->n + k > (int)sizeof a->b) {
				break;
			}
			memcpy(a->b + a->n, needle->b, (size_t)k);
			a->n += k;
		} else {
			a->b[a->n++] = pool[frand(sizeof pool)];
		}
	}
}

static void
bindArg(sqlite3_stmt *st, int index, const FArg *a)
{
	switch (a->type) {
	case SQLITE_INTEGER: sqlite3_bind_int64(st, index, a->i); break;
	case SQLITE_FLOAT: sqlite3_bind_double(st, index, a->d); break;
	case SQLITE_TEXT: sqlite3_bind_text(st, index, (const char *)a->b, a->n, SQLITE_TRANSIENT); break;
	case SQLITE_BLOB: sqlite3_bind_blob(st, index, a->n == 0 ? "" : (const void *)a->b, a->n, SQLITE_TRANSIENT); break;
	default: sqlite3_bind_null(st, index); break;
	}
}

/* steps st once: a description of its answer (code, type, value or message) */
static void
answerOf(sqlite3_stmt *st, char *out, size_t size)
{
	int rc = sqlite3_step(st), type, n, i;
	size_t w;
	const uint8_t *p;

	if (rc != SQLITE_ROW) {
		snprintf(out, size, "E%d %s", rc, sqlite3_errmsg(sqlite3_db_handle(st)));
		sqlite3_reset(st);
		return;
	}
	type = sqlite3_column_type(st, 0);
	if (type == SQLITE_INTEGER) {
		snprintf(out, size, "I%lld", (long long)sqlite3_column_int64(st, 0));
	} else if (type == SQLITE_NULL) {
		snprintf(out, size, "N");
	} else {
		p = type == SQLITE_TEXT ? sqlite3_column_text(st, 0) : sqlite3_column_blob(st, 0);
		n = sqlite3_column_bytes(st, 0);
		w = (size_t)snprintf(out, size, "%c%d:", type == SQLITE_TEXT ? 'T' : 'B', n);
		for (i = 0; i < n && w + 3 < size; i++) {
			w += (size_t)snprintf(out + w, size - w, "%02x", p[i]);
		}
	}
	sqlite3_reset(st);
}

static void
stopFunction(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
	(void)argc;
	(void)argv;
	sqlite3_result_error_code(ctx, SQLITE_INTERRUPT);
}

static void
testFunctions(void)
{
	int64_t db = memoryDb();
	sqlite3 *ref = NULL;
	sqlite3_stmt *mine[2], *theirs[2];
	char a[1024], b[1024];
	int round, i, differ = 0, matches = 0;
	const char *s;

	check(sqlite3_open_v2(":memory:", &ref, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) == SQLITE_OK,
	      "functions: reference connection");
	sqlite3_prepare_v2(raw(db), "SELECT instr(?1, ?2)", -1, &mine[0], NULL);
	sqlite3_prepare_v2(raw(db), "SELECT replace(?1, ?2, ?3)", -1, &mine[1], NULL);
	sqlite3_prepare_v2(ref, "SELECT instr(?1, ?2)", -1, &theirs[0], NULL);
	sqlite3_prepare_v2(ref, "SELECT replace(?1, ?2, ?3)", -1, &theirs[1], NULL);
	/* round 0 with the default LENGTH, round 1 with 60 bytes (SQLITE_TOOBIG paths) */
	for (round = 0; round < 2; round++) {
		if (round == 1) {
			sl_set_limit(db, SL_LIMIT_LENGTH, 60);
			sqlite3_limit(ref, SQLITE_LIMIT_LENGTH, 60);
		}
		for (i = 0; i < 40000; i++) {
			FArg x, y, z;
			int f = (int)frand(2);

			randomArg(&y, NULL, 6);
			randomArg(&x, &y, round == 0 ? 120 : 70);
			randomArg(&z, NULL, 12);
			bindArg(mine[f], 1, &x);
			bindArg(mine[f], 2, &y);
			bindArg(theirs[f], 1, &x);
			bindArg(theirs[f], 2, &y);
			if (f == 1) {
				bindArg(mine[f], 3, &z);
				bindArg(theirs[f], 3, &z);
			}
			answerOf(mine[f], a, sizeof a);
			answerOf(theirs[f], b, sizeof b);
			if (strcmp(a, b) != 0) {
				if (differ++ < 5) {
					check(0, "functions: %s differs: plugin %s, SQLite %s", f ? "replace" : "instr", a, b);
				}
			} else {
				checks++;
			}
			if (f == 0 && a[0] == 'I' && strcmp(a, "I0") != 0) {
				matches++;
			}
			dstr(&answers, a);
		}
	}
	check(differ == 0, "functions: %d answers differ from SQLite's", differ);
	check(matches > 10000, "functions: only %d instr matches", matches);
	for (i = 0; i < 2; i++) {
		sqlite3_finalize(mine[i]);
		sqlite3_finalize(theirs[i]);
	}
	sqlite3_close(ref);
	sl_set_limit(db, SL_LIMIT_LENGTH, INT64_MAX);
	/* named cases */
	s = val(db, "SELECT instr('h\xc3\xa9llo', 'l'), instr(x'0102', x'02'), instr('abc', ''), instr(NULL, 'a') IS NULL,"
	            " instr('ab', x'62'), instr(12345, 34), replace('aaaa', 'aa', 'b'), replace('abc', '', 'x'),"
	            " replace('abc', 'b', NULL) IS NULL, replace('a\xc3\xa9\xc3\xa9', '\xc3\xa9', 'e')");
	check(strcmp(s, "3|2|1|1|2|3|bb|abc|1|aee") == 0, "functions: named cases %s", s);
	dstr(&answers, s);
	/* deterministic and innocuous, as the built-ins: an index, a view and a trigger use them */
	check(ex(db, "CREATE TABLE f(a TEXT); CREATE INDEX fi ON f(instr(a, 'x'));"
	             "CREATE VIEW fv AS SELECT replace(a, 'x', 'y') AS r FROM f;"
	             "CREATE TABLE g(b); CREATE TRIGGER ft AFTER INSERT ON f BEGIN INSERT INTO g VALUES(instr(new.a, 'x')); END;"
	             "INSERT INTO f VALUES('abx'), ('x'), ('none')") == SQLITE_OK,
	      "functions: index, view, trigger: %s", sqlite3_errmsg(raw(db)));
	s = val(db, "SELECT (SELECT group_concat(r, ',') FROM fv), (SELECT group_concat(b, ',') FROM g),"
	            " (SELECT count(*) FROM f WHERE instr(a, 'x') = 1)");
	check(strcmp(s, "aby,y,none|3,1,0|1") == 0, "functions: through index, view and trigger %s", s);
	s = val(db, "PRAGMA integrity_check");
	check(strcmp(s, "ok") == 0, "functions: integrity with the index %s", s);
	sl_release(db);
}

/*** unhex, trim, ltrim and rtrim with a set (c-engine-2): the plugin's against SQLite's ***/

typedef struct {
	int type;
	uint8_t b[4200];
	int n;
	int64_t i;
	double d;
} SArg;

typedef struct {
	const char *b;
	int n;
} Token;

/* ASCII, hex digits, characters of 2 to 4 bytes, lone first bytes and 10xxxxxx bytes, overlong and
   surrogate forms, 0xFF, 0 */
static const Token setTokens[] = {
	{ "a", 1 }, { "b", 1 }, { " ", 1 }, { "-", 1 }, { "0", 1 }, { "7", 1 }, { "f", 1 }, { "A", 1 },
	{ "\xc3\xa9", 2 }, { "\xc3", 1 }, { "\xa9", 1 }, { "\x80", 1 }, { "\xbf", 1 }, { "\xe6\x97\xa5", 3 },
	{ "\xf0\x9f\x98\x80", 4 }, { "\xc0\x80", 2 }, { "\xed\xa0\x80", 3 }, { "\xff", 1 }, { "\xc3\xa9\xa9", 3 },
	{ "\xc3\xc3", 2 }, { "\xc2\x80", 2 }, { "\xe0\x80\x80", 3 }, { "", 1 } /* a 0 byte */, { "\xfe\xbf", 2 },
};

static void
sAppend(SArg *a, const void *b, int n, int max)
{
	if (a->n + n <= max) {
		memcpy(a->b + a->n, b, (size_t)n);
		a->n += n;
	}
}

/* a random set (Y) of up to `tokens' tokens */
static void
randomSet(SArg *a, int tokens, int max)
{
	uint32_t t = frand(100);
	int target = (int)frand((uint32_t)tokens + 1), k;

	a->type = SQLITE_NULL;
	a->n = 0;
	a->i = 0;
	a->d = 0.0;
	a->type = t < 3 ? SQLITE_NULL : t < 6 ? SQLITE_INTEGER : t < 8 ? SQLITE_FLOAT : t < 85 ? SQLITE_TEXT : SQLITE_BLOB;
	if (a->type == SQLITE_INTEGER) {
		a->i = (int64_t)frand(300) - 50;
		return;
	}
	if (a->type == SQLITE_FLOAT) {
		a->d = (double)frand(400) / 4.0;
		return;
	}
	for (k = 0; k < target; k++) {
		const Token *x = &setTokens[frand(sizeof setTokens / sizeof setTokens[0])];

		if (frand(6) == 0) {
			/* a first byte with a run of 10xxxxxx bytes of its own length */
			int run = (int)frand(6) + 1, r;

			sAppend(a, "\xe2", 1, max);
			for (r = 0; r < run; r++) {
				sAppend(a, frand(2) ? "\xa9" : "\x81", 1, max);
			}
		} else {
			sAppend(a, x->b, x->n, max);
		}
	}
}

/* the characters of a set as the function splits it: trim with SQLITE_SKIP_UTF8 up to the first 0
   byte, unhex with Utf8Read over every byte; answers their count, starts in at[] and lengths in len[] */
static int
setCharacters(const SArg *set, int forHex, int *at, int *len, int max)
{
	int i = 0, n = 0;

	if (set->type != SQLITE_TEXT && set->type != SQLITE_BLOB) {
		return 0;
	}
	while (i < set->n && n < max && (forHex || set->b[i] != 0)) {
		int from = i;

		if (set->b[i++] >= 0xC0) {
			while (i < set->n && (set->b[i] & 0xC0) == 0x80) {
				i++;
			}
		}
		at[n] = from;
		len[n++] = i - from;
	}
	return n;
}

/* a random X for a set: for trim, characters of the set, a middle of tokens and runs of 10xxxxxx
   bytes, characters of the set again; for unhex, pairs of hex digits with characters of the set
   between them, sometimes a single digit or a token */
static void
randomSetInput(SArg *a, const SArg *set, int forHex, int max)
{
	static const char hexDigits[] = "0123456789abcdefABCDEF";
	static int at[4200], len[4200];
	uint32_t t = frand(100);
	int nChars = setCharacters(set, forHex, at, len, 4200), target = (int)frand((uint32_t)max + 1), part;

	a->type = SQLITE_NULL;
	a->n = 0;
	a->i = 0;
	a->d = 0.0;
	a->type = t < 3 ? SQLITE_NULL : t < 6 ? SQLITE_INTEGER : t < 8 ? SQLITE_FLOAT : t < 85 ? SQLITE_TEXT : SQLITE_BLOB;
	if (a->type == SQLITE_INTEGER) {
		a->i = forHex ? (int64_t)frand(1000000) : (int64_t)frand(100000) - 100;
		return;
	}
	if (a->type == SQLITE_FLOAT) {
		a->d = (double)frand(4000) / 8.0;
		return;
	}
	for (part = 0; part < 3 && a->n < target; part++) {
		int pieces = (int)frand(1 + (uint32_t)target / 3), k;

		for (k = 0; k < pieces && a->n < target; k++) {
			uint32_t what = frand(20);

			if (forHex ? what < 9 : part != 1 && what < 17) {
				if (forHex) {
					char pair[2];

					pair[0] = hexDigits[frand(sizeof hexDigits - 1)];
					pair[1] = hexDigits[frand(sizeof hexDigits - 1)];
					sAppend(a, pair, 2, max);
				} else if (nChars > 0) {
					int c = (int)frand((uint32_t)nChars);

					sAppend(a, set->b + at[c], len[c], max);
				}
			} else if (forHex && what < 18 && nChars > 0) {
				int c = (int)frand((uint32_t)nChars);

				sAppend(a, set->b + at[c], len[c], max);
			} else if (forHex && what == 18) {
				sAppend(a, &hexDigits[frand(sizeof hexDigits - 1)], 1, max);
			} else if (frand(4) == 0) {
				int run = (int)frand(9), r;

				if (frand(2)) {
					sAppend(a, "\xe2", 1, max);
				}
				for (r = 0; r < run; r++) {
					sAppend(a, frand(2) ? "\xa9" : "\x81", 1, max);
				}
			} else {
				const Token *x = &setTokens[frand(sizeof setTokens / sizeof setTokens[0])];

				sAppend(a, x->b, x->n, max);
			}
		}
	}
}

static void
bindSArg(sqlite3_stmt *st, int index, const SArg *a)
{
	switch (a->type) {
	case SQLITE_INTEGER: sqlite3_bind_int64(st, index, a->i); break;
	case SQLITE_FLOAT: sqlite3_bind_double(st, index, a->d); break;
	case SQLITE_TEXT: sqlite3_bind_text(st, index, (const char *)a->b, a->n, SQLITE_TRANSIENT); break;
	case SQLITE_BLOB: sqlite3_bind_blob(st, index, a->n == 0 ? "" : (const void *)a->b, a->n, SQLITE_TRANSIENT); break;
	default: sqlite3_bind_null(st, index); break;
	}
}

static void
testSetFunctions(void)
{
	static const char *const names[4] = { "unhex", "trim", "ltrim", "rtrim" };
	static char a[20000], b[20000];
	static SArg x, y;
	int64_t db = memoryDb();
	sqlite3 *ref = NULL;
	sqlite3_stmt *mine[4], *theirs[4];
	int round, i, f, differ = 0, nonNull[4] = { 0, 0, 0, 0 }, changed[4] = { 0, 0, 0, 0 }, calls = 0;
	const char *s;
	char sql[64];

	check(sqlite3_open_v2(":memory:", &ref, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) == SQLITE_OK,
	      "set functions: reference connection");
	for (f = 0; f < 4; f++) {
		snprintf(sql, sizeof sql, "SELECT %s(?1, ?2)", names[f]);
		sqlite3_prepare_v2(raw(db), sql, -1, &mine[f], NULL);
		sqlite3_prepare_v2(ref, sql, -1, &theirs[f], NULL);
	}
	/* round 0: short inputs, the default LENGTH; round 1: LENGTH 60 (SQLITE_TOOBIG of trim's table
	   from 6 characters on); round 2: long inputs (X up to 4,000 bytes, Y up to 400) */
	for (round = 0; round < 3; round++) {
		int count = round == 2 ? 3000 : 50000;

		if (round == 1) {
			sl_set_limit(db, SL_LIMIT_LENGTH, 60);
			sqlite3_limit(ref, SQLITE_LIMIT_LENGTH, 60);
		} else if (round == 2) {
			sl_set_limit(db, SL_LIMIT_LENGTH, INT64_MAX);
			sqlite3_limit(ref, SQLITE_LIMIT_LENGTH, (int)sl_set_limit(db, SL_LIMIT_LENGTH, -1));
		}
		for (i = 0; i < count; i++) {
			f = (int)frand(4);
			randomSet(&y, round == 2 ? 120 : 8, round == 2 ? 400 : 40);
			randomSetInput(&x, &y, f == 0, round == 2 ? 4000 : round == 1 ? 70 : 150);
			bindSArg(mine[f], 1, &x);
			bindSArg(mine[f], 2, &y);
			bindSArg(theirs[f], 1, &x);
			bindSArg(theirs[f], 2, &y);
			answerOf(mine[f], a, sizeof a);
			answerOf(theirs[f], b, sizeof b);
			calls++;
			if (strcmp(a, b) != 0) {
				if (differ++ < 5) {
					check(0, "set functions: %s differs: plugin %s, SQLite %s", names[f], a, b);
				}
			} else {
				checks++;
			}
			if (a[0] != 'N' && a[0] != 'E') {
				nonNull[f]++;
			}
			if (a[0] == 'T' && x.type == SQLITE_TEXT && atoi(a + 1) != x.n) {
				changed[f]++;
			}
			dstr(&answers, a);
		}
	}
	check(differ == 0, "set functions: %d of %d answers differ from SQLite's", differ, calls);
	/* the random inputs reach every path: blobs answered, texts trimmed */
	check(nonNull[0] > 3000 && changed[1] > 10000 && changed[2] > 5000 && changed[3] > 5000,
	      "set functions: %d unhex blobs, %d/%d/%d trimmed", nonNull[0], changed[1], changed[2], changed[3]);
	printf("-- set functions: %d calls equal to SQLite's (%d unhex blobs, %d/%d/%d texts trimmed)\n", calls - differ,
	       nonNull[0], changed[1], changed[2], changed[3]);
	for (f = 0; f < 4; f++) {
		sqlite3_finalize(mine[f]);
		sqlite3_finalize(theirs[f]);
	}
	sqlite3_close(ref);
	sl_set_limit(db, SL_LIMIT_LENGTH, INT64_MAX);
	/* named cases (SQLite's documentation and func.c's comments); the one-argument forms stay SQLite's */
	s = val(db, "SELECT hex(unhex('AB CD', ' ')), unhex('A BCD', ' ') IS NULL, hex(unhex('ABCD')),"
	            " unhex('AB CD') IS NULL, hex(unhex('-ab-cd-', '-')), unhex('abc', '') IS NULL,"
	            " unhex(NULL, '') IS NULL, unhex('ab', NULL) IS NULL, hex(unhex('ab\xc3\xa9" "cd', '\xc3\xa9')),"
	            " trim('xxabxx', 'x'), ltrim('xxabxx', 'x'), rtrim('xxabxx', 'x'), trim('  ab  '),"
	            " trim('\xc3\xa9" "a\xc3\xa9', '\xc3\xa9'), trim('abc', '') , trim(NULL, 'a') IS NULL,"
	            " trim('abc', NULL) IS NULL, typeof(trim(x'616263', 'a')), trim(12321, 1)");
	check(strcmp(s, "ABCD|1|ABCD|1|ABCD|1|1|1|ABCD|ab|abxx|xxab|ab|a|abc|1|1|text|232") == 0,
	      "set functions: named cases %s", s);
	dstr(&answers, s);
	/* deterministic and innocuous, as the built-ins: an index, a view and a trigger use them */
	check(ex(db, "CREATE TABLE sf(a TEXT); CREATE INDEX sfi ON sf(trim(a, 'x'));"
	             "CREATE VIEW sfv AS SELECT unhex(a, 'x') AS u FROM sf;"
	             "CREATE TABLE sg(b); CREATE TRIGGER sft AFTER INSERT ON sf BEGIN INSERT INTO sg VALUES(rtrim(new.a, 'x')); END;"
	             "INSERT INTO sf VALUES('x0a'), ('ffx'), ('none')") == SQLITE_OK,
	      "set functions: index, view, trigger: %s", sqlite3_errmsg(raw(db)));
	s = val(db, "SELECT (SELECT group_concat(iif(u IS NULL, '-', hex(u)), ',') FROM sfv), (SELECT group_concat(b, ',') FROM sg),"
	            " (SELECT count(*) FROM sf WHERE trim(a, 'x') = 'ff')");
	check(strcmp(s, "0A,FF,-|x0a,ff,none|1") == 0, "set functions: through index, view and trigger %s", s);
	s = val(db, "PRAGMA integrity_check");
	check(strcmp(s, "ok") == 0, "set functions: integrity with the index %s", s);
	sl_release(db);
}


/*** Time slices and the deadline (SPEC 3.8, CS-M10, CS-M11, CS-m7) ***/

static int64_t
nowUs(void)
{
	return sl_clock_us();
}

/* prepares and fetches sql on db under a timeout (ms): the answer; *r the
   header of the last call; *wallUs the time of the whole run */
static int
timed(int64_t db, const char *sql, uint32_t timeoutMs, sl_fetch_result *r, Sink *k, int64_t *wallUs)
{
	size_t tail;
	int64_t err, h, t0 = nowUs();
	uint32_t info[8];
	sl_limits lim = limits(256, 0, 0, timeoutMs);
	int rc;

	memset(r, 0, sizeof *r);
	h = sl_prepare(db, (const uint8_t *)sql, strlen(sql), 0, 0, timeoutMs, &tail, &err, info);
	if (!isHandle(h)) {
		*wallUs = nowUs() - t0;
		return (int)h;
	}
	rc = drain(h, &lim, k, NULL, r);
	*wallUs = nowUs() - t0;
	sl_release(h);
	return rc;
}

#define LONG_COUNT "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c) SELECT count(*) FROM c"

static void
testTime(void)
{
	int64_t db = memoryDb(), st, wall, overs[5];
	Sink ref, k;
	sl_limits lim;
	sl_fetch_result r;
	sl_info_t info;
	int rc, calls = 0, slices = 0, i, cap;
	char *sql;
	const char *s;

	sl_info(&info);
	cap = (int)info.limitCaps[SL_LIMIT_LIKE_PATTERN_LENGTH];
	/* a slice ends a 200,000-row scan between rows; resuming gives the same rows */
	check(ex(db, "CREATE TABLE s(a INTEGER, b TEXT); WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c"
	             " WHERE i < 200000) INSERT INTO s SELECT i, 'r' || i FROM c") == SQLITE_OK, "time: setup");
	st = prep(db, "SELECT a, b FROM s ORDER BY a");
	lim = limits(4096, 0, 0, 0);
	sinkInit(&ref);
	check(drain(st, &lim, &ref, NULL, NULL) == SQLITE_DONE && ref.rows == 200000, "time: reference %u rows", ref.rows);
	lim = limits(4096, 0, 1, 0);
	sinkInit(&k);
	do {
		rc = sl_fetch(st, &lim, sinkRow, &k, &r);
		calls++;
		slices += (r.flags & SL_FETCH_SLICE) != 0;
	} while (rc == SQLITE_ROW);
	check(rc == SQLITE_DONE && k.len == ref.len && memcmp(k.text, ref.text, ref.len) == 0 && slices > 0
	      && calls > slices, "time: sliced scan %d calls, %d slices, answer %d", calls, slices, rc);
	printf("-- time: a 200,000-row scan with a 1 ms slice took %d calls (%d ended by the slice)\n", calls, slices);
	sinkFree(&k);
	sinkFree(&ref);
	sl_release(st);

	/* a timeout cuts an endless count (CS-M11) with TIMEOUT, within timeout + 100 ms; the
	   overshoot of a cut scan stays under 1 ms natively (the median of 5) */
	for (i = 0; i < 5; i++) {
		sinkInit(&k);
		rc = timed(db, LONG_COUNT, 30, &r, &k, &wall);
		check(rc == SL_TIMEOUT && (r.flags & (SL_FETCH_DEADLINE | SL_FETCH_RESET)) == (SL_FETCH_DEADLINE | SL_FETCH_RESET)
		      && r.callbacks > 0 && r.autocommitBefore == 1 && r.autocommitAfter == 1 && k.rows == 0
		      && r.elapsedUs >= 30000 && wall < 130000,
		      "time: endless count answers %d after %lld us (flags %#x)", rc, (long long)r.elapsedUs, r.flags);
		overs[i] = (int64_t)r.elapsedUs - 30000;
		sinkFree(&k);
	}
	for (i = 1; i < 5; i++) {          /* insertion sort: the median is overs[2] */
		int64_t v = overs[i];
		int j = i;

		for (; j > 0 && overs[j - 1] > v; j--) {
			overs[j] = overs[j - 1];
		}
		overs[j] = v;
	}
	printf("-- time: overshoot of a cut scan (30 ms timeout): median %lld us, max %lld us\n", (long long)overs[2],
	       (long long)overs[4]);
	if (!WASM) {
		check(overs[2] < 1000, "time: the overshoot of a cut scan is %lld us", (long long)overs[2]);
	}
	dput(&answers, SL_TIMEOUT);

	/* SQLITE_INTERRUPT that the deadline did not cause is never TIMEOUT */
	sqlite3_create_function(raw(db), "stop", 0, SQLITE_UTF8, NULL, stopFunction, NULL, NULL);
	sinkInit(&k);
	rc = timed(db, "SELECT stop()", 1000, &r, &k, &wall);
	check(rc == SQLITE_INTERRUPT && (r.flags & SL_FETCH_DEADLINE) == 0 && (r.flags & SL_FETCH_RESET) != 0,
	      "time: an interrupt without the deadline answers %d (flags %#x)", rc, r.flags);
	rc = timed(db, "SELECT stop()", 0, &r, &k, &wall);
	check(rc == SQLITE_INTERRUPT, "time: an interrupt without a timeout answers %d", rc);
	dput(&answers, rc);
	sinkFree(&k);

	/* a cut SELECT inside BEGIN leaves the transaction open */
	ex(db, "BEGIN; INSERT INTO s VALUES(0, 'zero')");
	sinkInit(&k);
	rc = timed(db, LONG_COUNT, 20, &r, &k, &wall);
	check(rc == SL_TIMEOUT && r.autocommitBefore == 0 && r.autocommitAfter == 0,
	      "time: a cut SELECT in BEGIN answers %d, autocommit %d -> %d", rc, r.autocommitBefore, r.autocommitAfter);
	sinkFree(&k);
	s = q(db, "SELECT count(*) FROM s");
	check(strcmp(s, "200001;") == 0, "time: the transaction still holds its row: %s", s);
	check(ex(db, "ROLLBACK") == SQLITE_OK, "time: ROLLBACK after a cut SELECT");
	dput(&answers, r.autocommitAfter);

	/* CS-m7: after a TIMEOUT, a forced allocation failure and an SL_E_NOMEM exit, no deadline is left
	   armed: SQL run on the connection outside the engine (which never arms it) completes */
	sinkInit(&k);
	rc = timed(db, LONG_COUNT, 5, &r, &k, &wall);
	check(rc == SL_TIMEOUT, "time (CS-m7): first a timeout (%d)", rc);
	sl_test_force_alloc_failure(1, 0);
	timed(db, "SELECT count(*) FROM s", 50, &r, &k, &wall);      /* whatever it answers */
	sl_test_force_alloc_failure(0, 0);
	sinkFree(&k);
	st = prep(db, "SELECT b FROM s ORDER BY a LIMIT 3");
	sinkInit(&k);
	k.refuseAt = 1;
	lim = limits(16, 0, 0, 50);
	rc = sl_fetch(st, &lim, sinkRow, &k, &r);
	check(rc == SL_E_NOMEM, "time (CS-m7): the sink's refusal answers %d", rc);
	sinkFree(&k);
	sl_release(st);
	s = val(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 300000) SELECT count(*) FROM c");
	check(strcmp(s, "300000") == 0, "time (CS-m7): a statement after them answers %s", s);
	check(ex(db, "BEGIN; INSERT INTO s VALUES(-1, 'x'); ROLLBACK") == SQLITE_OK, "time (CS-m7): ROLLBACK runs");
	dstr(&answers, s);
	/* CS-m7: a schema load runs inside prepare, under its timeout */
	{
		int64_t fdb;
		size_t tail;
		int64_t err;
		uint32_t info8[8];
		char *ddl = malloc(64 * 1024), *p;
		int t, c;
		int64_t h;

		removeFile("schema.db");
		fdb = openFile("schema.db", SL_OPEN_CREATE, NULL);
		ex(fdb, "BEGIN");
		for (t = 0; t < 4000; t++) {
			p = ddl;
			p += sprintf(p, "CREATE TABLE t%d(", t);
			for (c = 0; c < 30; c++) {
				p += sprintf(p, "%sc%d INTEGER CHECK (c%d > 0) DEFAULT 1", c ? ", " : "", c, c);
			}
			sprintf(p, ")");
			ex(fdb, ddl);
		}
		check(ex(fdb, "COMMIT") == SQLITE_OK, "time (CS-m7): the schema");
		sl_release(fdb);
		free(ddl);
		fdb = openFile("schema.db", 0, NULL);
		h = sl_prepare(fdb, (const uint8_t *)"SELECT count(*) FROM t1", 23, 0, 0, 1, &tail, &err, info8);
		check(h == SL_TIMEOUT, "time (CS-m7): a schema load under a 1 ms timeout answers %lld", (long long)h);
		dput(&answers, h);
		h = sl_prepare(fdb, (const uint8_t *)"SELECT count(*) FROM t1", 23, 0, 0, 0, &tail, &err, info8);
		check(isHandle(h), "time (CS-m7): then without a timeout %lld", (long long)h);
		sl_release(h);
		sl_release(fdb);
		removeFile("schema.db");
	}

	/* CS-M10: the long opcodes under a 50 ms deadline */
	{
		static const char *const cases[] = {
			/* instr and replace: linear now (SQLite's took 73.7 s and 72.4 s) */
			"SELECT instr(printf('%.*c', 2000000, 'a'), printf('%.*c', 1000000, 'a') || 'b')",
			"SELECT length(replace(printf('%.*c', 2000000, 'a'), printf('%.*c', 1000000, 'a') || 'b', 'x'))",
			"SELECT instr(printf('%.*c', 1000000, 'a'), printf('%.*c', 500000, 'a') || 'b')",
			"SELECT length(replace(printf('%.*c', 2000000, 'a'), 'aa', 'b'))",
			/* unhex, trim, ltrim and rtrim with a set: linear now (c-engine-2; the reviewer's inputs:
			   SQLite's ltrim took 117.8 s with |X| = 200,000, its unhex 8.0 s at 100,000) */
			"SELECT length(ltrim(printf('%.*c', 200000, 'a'), printf('%.*c', 200000, 'b') || 'a'))",
			"SELECT length(rtrim(printf('%.*c', 200000, 'a'), printf('%.*c', 200000, 'b') || 'a'))",
			"SELECT length(trim(printf('%.*c', 200000, 'a'), printf('%.*c', 200000, 'b') || 'a'))",
			"SELECT length(unhex(printf('%.*c', 200000, 'z'), printf('%.*c', 200000, 'y') || 'z'))",
			"SELECT length(unhex(replace(hex(zeroblob(49999)),'0','z'), replace(hex(zeroblob(49999)),'0','y')||'z'))",
			"SELECT length(ltrim(replace(hex(zeroblob(49999)),'0','z'), replace(hex(zeroblob(4000)),'0','y')||'z'))",
			"SELECT length(trim(replace(hex(zeroblob(49999)),'0','z'), replace(hex(zeroblob(4000)),'0','y')||'z'))",
			"SELECT length(rtrim(replace(hex(zeroblob(49999)),'0','z'), replace(hex(zeroblob(4000)),'0','y')||'z'))",
			/* sets of longer characters (SQLite's compared every one before the last): 50,000 x 'é'
			   against 40,000 x '日' then 'é'; 50,000 x '日' against 40,000 x '€' then '日' */
			"SELECT length(trim(replace(hex(zeroblob(50000)), '00', '\xc3\xa9'),"
			" replace(hex(zeroblob(40000)), '00', '\xe6\x97\xa5') || '\xc3\xa9'))",
			"SELECT length(unhex(replace(hex(zeroblob(50000)), '00', '\xe6\x97\xa5'),"
			" replace(hex(zeroblob(40000)), '00', '\xe2\x82\xac') || '\xe6\x97\xa5'))",
			NULL
		};
		static const char *const expected[] = { "0;", "2000000;", "0;", "1000000;", "0;", "0;", "0;", "0;", "0;",
		                                        "0;", "0;", "0;", "0;", "0;" };

		for (i = 0; cases[i] != NULL; i++) {
			sinkInit(&k);
			rc = timed(db, cases[i], 50, &r, &k, &wall);
			check(rc == SQLITE_DONE && strcmp(k.text, expected[i]) == 0 && wall < 150000,
			      "time (CS-M10): case %d answers %d (%s) after %lld us", i, rc, k.text != NULL ? k.text : "",
			      (long long)wall);
			printf("-- time: CS-M10 case %d: %lld us\n", i, (long long)wall);
			dput(&answers, rc);
			sinkFree(&k);
		}
	}
	/* an endless filter with instr (a value per row, so that SQLite cannot hoist it): cut by the timeout */
	sinkInit(&k);
	rc = timed(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c) SELECT count(*) FROM c"
	               " WHERE instr(printf('%.*c', 100000, 'a') || i, 'ab')", 50, &r, &k, &wall);
	check(rc == SL_TIMEOUT && wall < 150000, "time: an endless instr filter answers %d after %lld us", rc,
	      (long long)wall);
	sinkFree(&k);
	/* LIKE and GLOB stay SQLite's (section 10, Q6): a pattern above the cap is refused; at the cap
	   over 100,000 characters they end within timeout + 100 ms; the 1,000,000-character time is recorded */
	sql = malloc(400000);
	{
		static const char *const ops[2][2] = { { "LIKE", "%" }, { "GLOB", "*" } };
		int o, lengths[3];

		lengths[0] = cap;
		lengths[1] = cap + 1;
		lengths[2] = 10000;
		for (o = 0; o < 2; o++) {
			int l;

			for (l = 0; l < 3; l++) {
				char *p = sql;
				int j;

				p += sprintf(p, "SELECT printf('%%.*c', 100000, 'a') %s '%s", ops[o][0], ops[o][1]);
				for (j = 0; j < lengths[l] - 2; j++) {
					*p++ = 'a';
				}
				sprintf(p, "b'");
				sinkInit(&k);
				rc = timed(db, sql, 50, &r, &k, &wall);
				if (l == 0) {
					check(rc == SQLITE_DONE && strcmp(k.text, "0;") == 0 && wall < 150000,
					      "time: %s with a pattern of %d over 100,000 answers %d after %lld us", ops[o][0], lengths[l], rc,
					      (long long)wall);
					printf("-- time: %s at the cap (%d) over 100,000 characters: %lld us\n", ops[o][0], cap,
					       (long long)wall);
				} else {
					check(rc == SQLITE_ERROR && wall < 150000, "time: %s with a pattern of %d answers %d", ops[o][0],
					      lengths[l], rc);
				}
				dput(&answers, rc);
				sinkFree(&k);
			}
			/* the bound at the cap: 1,000,000 characters (not interruptible: recorded) */
			{
				char *p = sql;
				int j;

				p += sprintf(p, "SELECT printf('%%.*c', 1000000, 'a') %s '%s", ops[o][0], ops[o][1]);
				for (j = 0; j < cap - 2; j++) {
					*p++ = 'a';
				}
				sprintf(p, "b'");
				sinkInit(&k);
				rc = timed(db, sql, 50, &r, &k, &wall);
				check(rc == SQLITE_DONE && strcmp(k.text, "0;") == 0, "time: %s at the cap over 1,000,000 answers %d",
				      ops[o][0], rc);
				printf("-- time: %s at the cap (%d) over 1,000,000 characters: %lld us (%.2f ns per character x pattern"
				       " character)\n", ops[o][0], cap, (long long)wall, (double)wall * 1000.0 / 1e6 / cap);
				sinkFree(&k);
			}
		}
	}
	free(sql);
	sl_release(db);
}


/*** Measurements for lane 88 and the docs (--measure; printed, never compared) ***/

/* Measured 2026-12-03 on this host (x86_64, clang -O2; engine-wasm: emcc -m64,
   sqlite3.c at -Os, node 24.19, NODERAWFS):
   - lane 88's slice query: first call 271 ms natively, 414 ms in wasm (the
     sort); the worst later call 2.0 ms in both (256 rows per call), so
     lane 88's threshold is max(200 ms, 1.5 x 2.0 ms) = 200 ms;
   - cut at 20/50/100/200 ms: count(DISTINCT) overshoots at most 0.6 ms
     natively, 0.5 ms in wasm; the ORDER BY's sorter at most 3.3 ms
     natively, 12.2 ms in wasm (count(DISTINCT) uncut: 1.66 s natively,
     3.14 s in wasm);
   - the progress handler (every 1000 opcodes) on a 3,000,000-row aggregate:
     +0.0 % natively, +0.1 % in wasm; with a deadline armed (a clock read per
     callback) +0.5 % and +1.5 %;
   - instr + replace on 200,000 short rows: 54 ms against SQLite's 57 ms
     natively, 116 ms against 104 ms in wasm. */

static double
ms(int64_t us)
{
	return (double)us / 1000.0;
}

static void
measure(void)
{
	int64_t db, st, t0, first = 0, worst = 0, wall, base = INT64_MAX, armed = INT64_MAX, plain = INT64_MAX;
	Sink k;
	sl_limits lim;
	sl_fetch_result r;
	int rc, calls = 0, i;
	uint64_t rows = 0;
	const char *agg = "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 3000000) SELECT sum(i) FROM c";

	/* lane 88's slice step (SPEC 6.3): a 1,000,000-row file database built by one recursive CTE, its
	   ORDER BY fetched with the platform's default slice, rows per batch and byte cap */
	removeFile("slice.db");
	db = openFile("slice.db", SL_OPEN_CREATE, NULL);
	t0 = nowUs();
	check(ex(db, "CREATE TABLE t(x INTEGER, r INTEGER);"
	             "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 1000000)"
	             " INSERT INTO t SELECT x, random() FROM c") == SQLITE_OK, "measure: the slice table");
	printf("-- measure: the 1,000,000-row table built in %lld ms\n", (long long)((nowUs() - t0) / 1000));
	st = prep(db, "SELECT x, r FROM t ORDER BY r");
	lim = limits(256, 0, UINT32_MAX, 0);
	sinkInit(&k);
	t0 = nowUs();
	do {
		int64_t c0 = nowUs(), d;

		rc = sl_fetch(st, &lim, sinkRow, &k, &r);
		d = nowUs() - c0;
		if (calls == 0) {
			first = d;
		} else if (d > worst) {
			worst = d;
		}
		calls++;
		rows += r.rows;
		if (k.len > (1u << 20)) {          /* keep the sink small */
			k.len = 0;
			k.text[0] = 0;
		}
	} while (rc == SQLITE_ROW);
	check(rc == SQLITE_DONE && rows == 1000000, "measure: the slice query answers %d after %llu rows", rc,
	      (unsigned long long)rows);
	printf("-- measure: slice query (ORDER BY of 1,000,000 rows, slice %u ms): first call %.1f ms, worst later call"
	       " %.1f ms over %d calls, total %lld ms\n", WASM ? 20u : 50u, ms(first), ms(worst), calls,
	       (long long)((nowUs() - t0) / 1000));
	printf("-- measure: lane 88 threshold max(200 ms, 1.5 x worst) = %.0f ms\n",
	       1.5 * ms(worst) > 200.0 ? 1.5 * ms(worst) : 200.0);
	sinkFree(&k);
	sl_release(st);
	/* the overshoot of a cut aggregate: the sort of the same table cut by short timeouts */
	{
		static const uint32_t timeouts[] = { 20, 50, 100, 200 };

		for (i = 0; i < 4; i++) {
			sinkInit(&k);
			rc = timed(db, "SELECT x FROM t ORDER BY r", timeouts[i], &r, &k, &wall);
			printf("-- measure: ORDER BY of 1,000,000 rows cut at %u ms: answer %d after %u rows, elapsed %.1f ms,"
			       " overshoot %.1f ms\n", timeouts[i], rc, k.rows, ms((int64_t)r.elapsedUs),
			       (double)ms((int64_t)r.elapsedUs) - timeouts[i]);
			sinkFree(&k);
			sinkInit(&k);
			rc = timed(db, "SELECT count(DISTINCT r) FROM t", timeouts[i], &r, &k, &wall);
			printf("-- measure: count(DISTINCT) of 1,000,000 rows cut at %u ms: answer %d, elapsed %.1f ms,"
			       " overshoot %.1f ms\n", timeouts[i], rc, ms((int64_t)r.elapsedUs), (double)ms((int64_t)r.elapsedUs) - timeouts[i]);
			sinkFree(&k);
		}
		sinkInit(&k);
		rc = timed(db, "SELECT count(DISTINCT r) FROM t", 0, &r, &k, &wall);
		printf("-- measure: count(DISTINCT) of 1,000,000 rows uncut: answer %d, %.1f ms\n", rc, ms((int64_t)r.elapsedUs));
		sinkFree(&k);
	}
	sl_release(db);
	removeFile("slice.db");

	/* the progress handler's cost: an aggregate of 3,000,000 rows with a deadline armed (a clock read
	   per callback), with the handler but no deadline, and without the handler; best of 3 */
	for (i = 0; i < 3; i++) {
		int64_t a = memoryDb();

		sinkInit(&k);
		timed(a, agg, 3600000, &r, &k, &wall);
		armed = wall < armed ? wall : armed;
		sinkFree(&k);
		sinkInit(&k);
		timed(a, agg, 0, &r, &k, &wall);
		plain = wall < plain ? wall : plain;
		sinkFree(&k);
		sqlite3_progress_handler(raw(a), 0, NULL, NULL);
		sinkInit(&k);
		timed(a, agg, 0, &r, &k, &wall);
		base = wall < base ? wall : base;
		sinkFree(&k);
		sl_release(a);
	}
	printf("-- measure: progress handler: %.1f ms without it, %.1f ms with it (%+.1f %%), %.1f ms with a deadline"
	       " armed (%+.1f %%)\n", ms(base), ms(plain), 100.0 * (double)(plain - base) / (double)base,
	       ms(armed), 100.0 * (double)(armed - base) / (double)base);

	/* instr and replace: the plugin's against SQLite's on ordinary inputs (no pathological case) */
	{
		int64_t a = memoryDb();
		sqlite3 *ref = NULL;
		const char *setup = "CREATE TABLE w(s TEXT); WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c"
		                    " WHERE i < 200000) INSERT INTO w SELECT 'row ' || i || ' of the table, some text' FROM c";
		const char *query = "SELECT sum(instr(s, '99')), sum(length(replace(s, 'e', 'EE'))) FROM w";
		int64_t mine = INT64_MAX, theirs = INT64_MAX;
		sqlite3_stmt *q1;

		sqlite3_open_v2(":memory:", &ref, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
		ex(a, setup);
		sqlite3_exec(ref, setup, NULL, NULL, NULL);
		for (i = 0; i < 3; i++) {
			int64_t t1 = nowUs();

			sqlite3_prepare_v2(raw(a), query, -1, &q1, NULL);
			sqlite3_step(q1);
			sqlite3_finalize(q1);
			t1 = nowUs() - t1;
			mine = t1 < mine ? t1 : mine;
			t1 = nowUs();
			sqlite3_prepare_v2(ref, query, -1, &q1, NULL);
			sqlite3_step(q1);
			sqlite3_finalize(q1);
			t1 = nowUs() - t1;
			theirs = t1 < theirs ? t1 : theirs;
		}
		printf("-- measure: instr + replace over 200,000 short rows: plugin %.1f ms, SQLite's %.1f ms\n", ms(mine),
		       ms(theirs));
		/* trim, ltrim, rtrim and unhex with a set (c-engine-2) on the same rows */
		query = "SELECT sum(length(trim(s, 'rw'))), sum(length(ltrim(s, 'or'))), sum(length(rtrim(s, 'xet'))),"
		        " sum(length(unhex(hex(s) || ' 0a', ' '))) FROM w";
		mine = theirs = INT64_MAX;
		for (i = 0; i < 3; i++) {
			int64_t t1 = nowUs();

			sqlite3_prepare_v2(raw(a), query, -1, &q1, NULL);
			sqlite3_step(q1);
			sqlite3_finalize(q1);
			t1 = nowUs() - t1;
			mine = t1 < mine ? t1 : mine;
			t1 = nowUs();
			sqlite3_prepare_v2(ref, query, -1, &q1, NULL);
			sqlite3_step(q1);
			sqlite3_finalize(q1);
			t1 = nowUs() - t1;
			theirs = t1 < theirs ? t1 : theirs;
		}
		printf("-- measure: trim + ltrim + rtrim + unhex with sets over 200,000 short rows: plugin %.1f ms,"
		       " SQLite's %.1f ms\n", ms(mine), ms(theirs));
		sqlite3_close(ref);
		sl_release(a);
	}
}


int
main(int argc, char **argv)
{
	int i, measuring = 0;
	uint64_t s[SL_STAT_SLOTS];

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
			dir = argv[++i];
		} else if (strcmp(argv[i], "--measure") == 0) {
			measuring = 1;
		} else {
			printf("usage: enginetest [--dir DIR] [--measure]\n");
			return 2;
		}
	}
	if (dir == NULL) {
		dir = WASM ? "/tmp/sltest" : "sltest";
	}
	mkdir(dir, 0777);
	srand(7);
	check(sl_init(UINT64_C(0xC0FFEE), SL_HOST_NATIVE) == 0, "init");
	testInfo();
	testOwnBuffers();     /* first: the widest row of the process */
	testSmoke();
	testOpen();
	testUris();
	testHandles();
	testCascade();
	testMemory();
	testMmap();
	testText();
	testPrepare();
	testBinds();
	testValues();
	testBatches();
	testBusy();
	testColumnsChanged();
	testGrowthUnderDeadline();
	testNullText();
	testLostTransaction();
	testStaleAndBackupDestination();
	testFiles();
	testExtensions();
	testBackups();
	testBlobs();
	testImages();
	testSessions();
	testCascadeEngine();
	testFunctions();
	testSetFunctions();
	testTime();
	if (measuring) {
		measure();
	}
	sl_stats(s);
	check(s[SL_STAT_BUGS] == 0, "stats: %llu plugin bugs", (unsigned long long)s[SL_STAT_BUGS]);
	check(s[SL_STAT_CLOSE_FALLBACKS] == 0, "stats: %llu close fallbacks", (unsigned long long)s[SL_STAT_CLOSE_FALLBACKS]);
	for (i = 0; i < SL_KINDS; i++) {
		check(s[i] == 0, "stats: %llu live objects of kind %d at the end", (unsigned long long)s[i], i);
	}
	printf("-- stats: opens %llu, open failures %llu, stale lookups %llu, cascade %llu, memory %llu B (high %llu B)\n",
	       (unsigned long long)s[SL_STAT_OPENS], (unsigned long long)s[SL_STAT_OPEN_FAILURES],
	       (unsigned long long)s[SL_STAT_STALE], (unsigned long long)s[SL_STAT_CASCADE],
	       (unsigned long long)s[SL_STAT_MEMORY_USED], (unsigned long long)s[SL_STAT_MEMORY_HIGHWATER]);
	check(sl_test_reentrancy_check() == 0, "reentrancy: %u nested engine calls", sl_test_reentrancy_check());
	sl_shutdown();
	check(sqlite3_memory_used() == 0, "shutdown: %lld bytes still allocated", (long long)sqlite3_memory_used());
	printf("answers %s %016llx %llu\n", answers.name, (unsigned long long)answers.h, (unsigned long long)answers.n);
	printf("answers %s %016llx %llu\n", textDigest.name, (unsigned long long)textDigest.h,
	       (unsigned long long)textDigest.n);
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
