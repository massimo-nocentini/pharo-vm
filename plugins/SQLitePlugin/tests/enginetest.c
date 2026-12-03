/* enginetest.c -- tests of the SQLitePlugin's engine (src/engine) through
 * slEngine.h, as tests/run-c-tests.sh builds them (lanes engine, engine-gcc,
 * engine-uchar, engine-asan, engine-wasm), with -DSL_TESTING.  SQLite's own
 * sqlite3.h is included for the reference calls on the raw objects
 * (sl_test_raw) and for the constants.
 *
 *   enginetest --dir DIR
 *
 * DIR is an empty directory for the test's database files (created when
 * missing).  Parts (work package 2): info and the option-set smoke (FTS5,
 * R*Tree, math, JSON, mmap compiled out), open and hardening, URIs, pragmas,
 * limits and db-config, handles, the close cascade, memory, mmap and a file
 * truncated under a cursor, the UTF-8 helpers.
 *
 * The last lines printed are "answers <name> <digest> <count>" lines: a
 * digest of every answer that must not depend on the platform (statuses,
 * SQLite codes, query results, text helper results; never a cap, a size or
 * a time); run-c-tests.sh compares them between lanes.
 */

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
# define _POSIX_C_SOURCE 200809L	/* truncate, mkdir */
#endif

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
	      && info.limitCaps[SL_LIMIT_PARSER_DEPTH] == 2500,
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
		check(rc == SQLITE_ERROR && strstr(sqlite3_errmsg(raw(db)), "too many attached databases - max 0") != NULL,
		      "hardening: ATTACH of a new file answers %d %s", rc, sqlite3_errmsg(raw(db)));
		dput(&answers, rc);
		check(access(path("new.db"), F_OK) != 0, "hardening: ATTACH created new.db");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_ERROR, "hardening: ATTACH of an existing file answers %d", rc);
		dput(&answers, rc);
		snprintf(sql, sizeof sql, "VACUUM INTO '%s'", path("vac.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_ERROR && access(path("vac.db"), F_OK) != 0, "hardening: VACUUM INTO answers %d", rc);
		dput(&answers, rc);
		rc = ex(db, "PRAGMA writable_schema=ON");
		check(rc == SQLITE_AUTH, "hardening: writable_schema answers %d", rc);
		rc = ex(db, "UPDATE sqlite_schema SET sql = 'x' WHERE name = 't'");
		check(rc == SQLITE_ERROR, "hardening: UPDATE sqlite_schema answers %d", rc);
		dput(&answers, rc);

		/* ATTACHED 1, the switches still off: an existing file attaches read-only, no new file */
		check(sl_set_limit(db, SL_LIMIT_ATTACHED, 1) == 0, "hardening: ATTACHED was not 0");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS n", path("new.db"));
		rc = ex(db, sql);
		check(rc == SQLITE_CANTOPEN && access(path("new.db"), F_OK) != 0, "hardening: ATTACH new (1) answers %d", rc);
		dput(&answers, rc);
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		check(ex(db, sql) == SQLITE_OK, "hardening: ATTACH existing (1) answers %s", sqlite3_errmsg(raw(db)));
		s = val(db, "SELECT x FROM o.t");
		check(strcmp(s, "42") == 0, "hardening: o.t %s", s);
		rc = ex(db, "INSERT INTO o.t VALUES(2)");
		check(rc == SQLITE_READONLY, "hardening: a write into the attached file answers %d", rc);
		dput(&answers, rc);
		check(ex(db, "DETACH o") == SQLITE_OK, "hardening: DETACH");
		/* allowAttach-like: ATTACH_CREATE and ATTACH_WRITE on */
		check(sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, 1) == 1
		      && sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, 1) == 1, "hardening: switches on");
		snprintf(sql, sizeof sql, "ATTACH '%s' AS o", path("other.db"));
		check(ex(db, sql) == SQLITE_OK && ex(db, "INSERT INTO o.t VALUES(2)") == SQLITE_OK && ex(db, "DETACH o") == 0,
		      "hardening: write after allowAttach %s", sqlite3_errmsg(raw(db)));
		sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_CREATE, 0);
		sl_db_config(db, SL_CONFIG_ENABLE_ATTACH_WRITE, 0);
		sl_set_limit(db, SL_LIMIT_ATTACHED, 0);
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
	check(sl_set_limit(db, SL_LIMIT_ATTACHED, 11) == 0 && sl_set_limit(db, SL_LIMIT_ATTACHED, 0) == 10,
	      "limits: ATTACHED above 10");
	check(sl_set_limit(db, SL_LIMIT_PARSER_DEPTH, 100) == 2500 && sl_set_limit(db, SL_LIMIT_PARSER_DEPTH, -1) == 100,
	      "limits: PARSER_DEPTH 100");
	sl_set_limit(db, SL_LIMIT_PARSER_DEPTH, 2500);
	check(sl_set_limit(db, SL_LIMIT_COUNT, 1) == SL_E_OPTION && sl_set_limit(db, -1, 1) == SL_E_OPTION,
	      "limits: index out of range");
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
			"PRAGMA MMAP_SIZE", NULL
		};
		sqlite3_int64 soft = sqlite3_soft_heap_limit64(-1);

		for (i = 0; denied[i] != NULL; i++) {
			rc = prepareCode(db, denied[i]);
			check(rc == SQLITE_AUTH, "pragmas: %s answers %d", denied[i], rc);
			dput(&answers, rc);
		}
		check(sqlite3_hard_heap_limit64(-1) == info.heapCap && sqlite3_soft_heap_limit64(-1) == soft,
		      "pragmas: the heap limits changed");
		rc = prepareCode(db, "PRAGMA cache_size=100");
		check(rc == SQLITE_OK, "pragmas: cache_size answers %d", rc);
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
	sl_set_limit(db, SL_LIMIT_ATTACHED, 2);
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
	sl_set_limit(db, SL_LIMIT_ATTACHED, 2);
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

	/* growth to 2,000 live objects; release-all picks a new nonce */
	many = malloc(2000 * sizeof *many);
	for (i = 0; i < 2000; i++) {
		many[i] = sl_open(":memory:", 0, NULL);
		if (!isHandle(many[i])) {
			check(0, "handles: open %d answers %lld", i, (long long)many[i]);
			break;
		}
	}
	check(sl_test_table_size() >= 2000 && stat1(SL_STAT_CONNECTIONS) == 2000, "handles: 2000 live, table %u",
	      sl_test_table_size());
	for (i = 0; i < 2000; i += 97) {
		check(sl_check(many[i], SL_KIND_CONNECTION) == 0, "handles: %d not live after growth", i);
	}
	nonce = sl_test_nonce();
	for (i = 0; i < 4; i++) {
		hs[i] = many[i * 500];
	}
	check(sl_release_all() == 2000, "handles: release-all");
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
	check(sl_set_heap_limit(0) == INT64_C(8) << 20 && sqlite3_hard_heap_limit64(-1) == info.heapCap,
	      "memory: 0 restores the cap");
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


int
main(int argc, char **argv)
{
	int i;
	uint64_t s[SL_STAT_SLOTS];

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
			dir = argv[++i];
		} else {
			printf("usage: enginetest --dir DIR\n");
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
	testSmoke();
	testOpen();
	testUris();
	testHandles();
	testCascade();
	testMemory();
	testMmap();
	testText();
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
