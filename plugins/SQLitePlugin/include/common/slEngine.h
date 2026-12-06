/* slEngine.h -- the interface between the glue of the SQLitePlugin
 * (src/common/SQLitePlugin.c, the only file that includes VM headers) and its
 * engine (src/engine/sl*.c, which wrap SQLite 3.54.1, the amalgamation
 * compiled by cmake/sqlite.cmake).  It holds no VM type and no SQLite type:
 * only src/engine/slPrivate.h includes sqlite3.h.
 *
 * The engine never builds an object: the glue validates the arguments,
 * copies every input word array into C locals (rule R9), calls the engine,
 * then allocates and fills the answer.  The engine checks again what it
 * depends on and answers misuse as the SL_E_* codes below, which the glue maps
 * to primitive failures.  Single-threaded by contract (SQLITE_THREADSAFE=0):
 * the VM calls primitives from one thread.
 *
 * Every engine function is hidden (SL_API): the plugin exports only the
 * module functions, the primitives and their accessor depths.
 */

#ifndef SL_ENGINE_H
#define SL_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
# define SL_API __attribute__((visibility("hidden")))   /* never exported from libSQLitePlugin */
#else
# define SL_API
#endif

/* The callback kit's operation (plugins/CallbackKit/include/cbk.h), which
   the glue passes to the kit calls below; opaque here */
struct cbk_op;

#define SL_PROTOCOL 1
#define SL_PLUGIN_VERSION "SQLitePlugin 1.0"

/* The host of the build (SPEC 3.13): its file system, not the JavaScript
   engine that runs it.  The glue decides it once, at module load. */
enum {
	SL_HOST_NATIVE = 0,     /* a native VM: durable files */
	SL_HOST_NODE = 1,       /* the node VM (NODERAWFS): no fsync, no locks between processes */
	SL_HOST_WEB = 2         /* the web VM (MEMFS): files saved with the image */
};

/* Plugin statuses (answers, never failures; SQLite's own answers are its
   extended result codes, all >= 0) */
enum {
	SL_TIMEOUT = -1,
	SL_NEED_GC = -2,
	SL_TABLE_FULL = -3,
	SL_BAD_VALUE = -4,
	SL_BAD_UTF8 = -5,
	SL_NOTHING = -6,              /* reserved */
	SL_BACKUP_DESTINATION = -7,
	SL_COLUMNS_CHANGED = -8,
	SL_INTERRUPTED_BY_USER = -9,  /* reserved: no signal handler (SPEC section 10, Q5) */
	SL_STALE_CURSOR = -10,
	SL_INTERNAL = -99
};

/* SQLITE_NOMEM, which the glue answers when the engine has no C memory for
   a copy (slEngine.h names no SQLite constant otherwise) */
enum { SL_SQLITE_NOMEM = 7 };

/* Misuse, mapped by the glue to primitive failures (SPEC 3.2) */
enum {
	SL_E_NOTFOUND = -1001,  /* stale, freed or forged handle -> PrimErrNotFound */
	SL_E_KIND = -1002,      /* a handle of another kind -> PrimErrBadArgument */
	SL_E_RANGE = -1003,     /* an offset or count out of range -> PrimErrBadIndex */
	SL_E_OPTION = -1004,    /* an option bit or a number out of range -> PrimErrBadArgument */
	SL_E_BUFFER = -1005,    /* a destination too small -> PrimErrBadArgument */
	SL_E_ALIAS = -1006,     /* an output that is also an input -> PrimErrBadArgument */
	SL_E_NOMEM = -1007,     /* no row could be built, the row stays pending -> PrimErrNoMemory (R12) */
	SL_E_BUSY = -1008       /* a handle a kit operation uses (R-K6), or a connection whose authorizer or
	                           progress block is running -> PrimErrInappropriate */
};

/* SQLite's storage classes */
enum { SL_INTEGER = 1, SL_FLOAT = 2, SL_TEXT = 3, SL_BLOB = 4, SL_NULL = 5 };

/* The plugin's limit indices (SPEC 3.10.3), mapped to SQLITE_LIMIT_* by name
   in slConn.c, so that no SQLite constant value is written in the image */
enum {
	SL_LIMIT_LENGTH = 0, SL_LIMIT_SQL_LENGTH = 1, SL_LIMIT_COLUMN = 2, SL_LIMIT_EXPR_DEPTH = 3,
	SL_LIMIT_COMPOUND_SELECT = 4, SL_LIMIT_VDBE_OP = 5, SL_LIMIT_FUNCTION_ARG = 6,
	SL_LIMIT_ATTACHED = 7, SL_LIMIT_LIKE_PATTERN_LENGTH = 8, SL_LIMIT_VARIABLE_NUMBER = 9,
	SL_LIMIT_TRIGGER_DEPTH = 10, SL_LIMIT_SCHEMA = 11, SL_LIMIT_TRIGGER_STEPS = 12,
	SL_LIMIT_PARSER_DEPTH = 13,
	SL_LIMIT_COUNT = 14
};

/* What primitiveInfo answers (SPEC 3.10.1), slot by slot */
#define SL_INFO_SLOTS 20
typedef struct {
	uint32_t protocol;              /*  1 */
	const char *pluginVersion;      /*  2 */
	const char *sqliteVersion;      /*  3 sqlite3_libversion() */
	const char *sourceId;           /*  4 sqlite3_sourceid() */
	const char *platform;           /*  5 "native" or "emscripten" */
	const char *host;               /*  6 "native", "node" or "web" */
	const char *persistence;        /*  7 "durable", "noFsync" or "onImageSave" */
	int threadsafe;                 /*  8 sqlite3_threadsafe() */
	int compileOptions;             /*  9 how many: sl_compile_option(0 .. compileOptions - 1) */
	uint32_t progressPeriod;        /* 10 VM opcodes between two progress callbacks */
	uint32_t defaultRows;           /* 11 rows per batch */
	uint32_t maxRows;               /* 12 */
	uint64_t defaultByteCap;        /* 13 bytes per batch */
	uint32_t timeSliceMs;           /* 14 */
	int64_t heapCap;                /* 15 the cap of the hard heap limit */
	int64_t heapLimit;              /* 16 the hard heap limit in effect */
	int64_t limitCaps[SL_LIMIT_COUNT];      /* 17 by the plugin's limit index */
	int64_t limitsAtOpen[SL_LIMIT_COUNT];   /* 18 */
	uint64_t maxHandles;            /* 19 */
	const char *defaultVfs;         /* 20 "unix" or "win32" */
} sl_info_t;

/* The module (SPEC 3.5): sl_init once per load (0, or SQLite's error code
   when sqlite3_initialize fails), sl_shutdown at unload */
SL_API int sl_init(uint64_t seed, int host);
SL_API void sl_shutdown(void);
SL_API void sl_info(sl_info_t *out);
SL_API const char *sl_compile_option(int index);   /* NULL past the last */

/*** Handles (SPEC 3.3) ***/

/* A handle is a SmallInteger
     (1 << 56) | kind << 57 | nonce << 40 | generation << 20 | index
   (index 20 bits, generation 20 bits, nonce 16 bits, kind 3 bits): always
   >= 2^56 and < 2^60, never equal to a status.  A handle of another kind
   than the call takes, or a SmallInteger that is not a handle at all,
   answers SL_E_KIND; a stale, freed, forged or previous-load handle
   SL_E_NOTFOUND. */
enum {
	SL_KIND_CONNECTION = 0,
	SL_KIND_STATEMENT = 1,
	SL_KIND_BLOB = 2,
	SL_KIND_BACKUP = 3,
	SL_KIND_SESSION = 4,
	SL_KINDS = 5
};

/* The plugin's open flags (SPEC 3.10.3), mapped to SQLITE_OPEN_*; every
   connection is opened with SQLITE_OPEN_EXRESCODE.  Read-only together with
   create, or any other bit, answers SL_E_OPTION. */
enum {
	SL_OPEN_READONLY = 1,     /* else read-write */
	SL_OPEN_CREATE = 2,
	SL_OPEN_URI = 4,
	SL_OPEN_MEMORY = 8,
	SL_OPEN_NOFOLLOW = 16,
	SL_OPEN_ALL = 31
};

/* The plugin's db-config indices (SPEC 3.10.3), mapped by name in slConn.c;
   ALLOW_ATTACH is the plugin's own (docs-api-6): the ATTACH grant, 0..10 */
enum {
	SL_CONFIG_ENABLE_FKEY = 0, SL_CONFIG_ENABLE_TRIGGER = 1, SL_CONFIG_ENABLE_VIEW = 2,
	SL_CONFIG_DEFENSIVE = 3, SL_CONFIG_TRUSTED_SCHEMA = 4, SL_CONFIG_ENABLE_ATTACH_CREATE = 5,
	SL_CONFIG_ENABLE_ATTACH_WRITE = 6, SL_CONFIG_FP_DIGITS = 7, SL_CONFIG_ENABLE_COMMENTS = 8,
	SL_CONFIG_ALLOW_ATTACH = 9, SL_CONFIG_COUNT = 10
};

/* What primitiveStatistics answers (SPEC 3.10.2), slot by slot */
enum {
	SL_STAT_CONNECTIONS = 0, SL_STAT_STATEMENTS, SL_STAT_BLOBS, SL_STAT_BACKUPS, SL_STAT_SESSIONS,
	SL_STAT_OPENS, SL_STAT_OPEN_FAILURES, SL_STAT_PREPARES, SL_STAT_FETCHES, SL_STAT_ROWS,
	SL_STAT_SLICES, SL_STAT_TIMEOUTS, SL_STAT_BUSY, SL_STAT_NEED_GC, SL_STAT_NO_MEMORY,
	SL_STAT_UTF8_REPLACED, SL_STAT_STALE, SL_STAT_CASCADE, SL_STAT_CLOSE_FALLBACKS, SL_STAT_BUGS,
	SL_STAT_MEMORY_USED, SL_STAT_MEMORY_HIGHWATER,
	SL_STAT_SLOTS = 22
};
SL_API void sl_stats(uint64_t out[SL_STAT_SLOTS]);

/* The process-wide hard heap limit (SPEC 3.9): 0 sets the cap, a value
   above the cap is clamped to it, a negative one answers SL_E_OPTION;
   otherwise the answer is the previous limit */
SL_API int64_t sl_set_heap_limit(int64_t bytes);

/*** Connections (SPEC 3.5, 3.6, 3.10.3) ***/

/* A connection handle, or SQLite's code of a failed open (the connection is
   closed again; its message is sqlite3_errstr's), SL_TABLE_FULL,
   SL_BAD_VALUE (a URI chose a refused VFS or nolock=1), SQLITE_NOMEM, or
   SL_E_OPTION (flags, or a VFS name outside the list of SPEC 3.6).
   pathUtf8 is NUL-terminated; vfs is NULL (the default VFS) or a name. */
SL_API int64_t sl_open(const char *pathUtf8, uint32_t flags, const char *vfs);

/* 1 when a live object was released (a connection with the close cascade of
   SPEC 3.5), 0 otherwise, for any value; SL_E_BUSY (nothing released) for
   a statement a kit operation steps, a connection with a live operation or
   whose authorizer or progress block runs (R-K6) */
SL_API int sl_release(int64_t h);

/* Closes every connection (with its cascade) and draws a new nonce, so that
   every handle is stale afterwards; answers the connections closed, or
   SL_E_BUSY (nothing closed) while a kit operation is live */
SL_API int sl_release_all(void);

/* 0 when h is a live handle of that kind, else SL_E_KIND or SL_E_NOTFOUND */
SL_API int sl_check(int64_t h, int kind);

/* 1 when name[0, length) is a VFS name a connection may use (SPEC 3.6) */
SL_API int sl_vfs_allowed(const char *name, size_t length);

/* sqlite3_errcode, sqlite3_extended_errcode, sqlite3_errmsg (UTF-8, valid
   until the connection's next call) and sqlite3_error_offset (-1 none) */
typedef struct {
	int code;
	int extendedCode;
	const char *message;
	size_t messageBytes;
	int offset;
} sl_error_t;
SL_API int sl_last_error(int64_t db, sl_error_t *out);   /* 0 or SL_E_* */

/* sqlite3_errstr(code); NULL when code is outside INT_MIN..INT_MAX */
SL_API const char *sl_errstr(int64_t code);

typedef struct {
	int64_t changes, totalChanges, lastInsertRowid;
	int autocommit;            /* 1 or 0 */
	int txnState;              /* sqlite3_txn_state(db, NULL): 0..2 */
	int readOnly;              /* sqlite3_db_readonly(db, "main"): -1, 0, 1 */
	const char *filename;      /* sqlite3_db_filename(db, "main"): "" for memory */
	int64_t cacheUsed;         /* SQLITE_DBSTATUS_CACHE_USED */
	uint32_t live[SL_KINDS];   /* live children by kind ([0] unused) */
} sl_conn_info_t;
SL_API int sl_connection_info(int64_t db, sl_conn_info_t *out);   /* 0 or SL_E_* */

/* The previous value of limit `index' (SL_LIMIT_*); value < 0 only queries,
   a value above the cap of SPEC 2.5 is clamped to it (in 64 bits), and
   ATTACHED also to the connection's ATTACH grant (SL_CONFIG_ALLOW_ATTACH) */
SL_API int64_t sl_set_limit(int64_t db, int index, int64_t value);

/* The value in effect of db-config `option' (SL_CONFIG_*); value < 0 only
   queries; the switches take 0 or 1, FP_DIGITS 4..23, ALLOW_ATTACH 0..10
   (else SL_E_OPTION).  ALLOW_ATTACH n is the only way to ATTACH files (and
   VACUUM INTO): it sets the grant, the ATTACHED limit to n and both ATTACH
   switches to n > 0; 0 takes the grant back */
SL_API int64_t sl_db_config(int64_t db, int option, int64_t value);

/*** Statements (SPEC 3.7, 3.10.5, 3.10.6) ***/

/* A value: a column of a row (sl_fetch gives them to the sink), or a
   parameter (sl_bind) */
enum { SL_BAD = 0 };          /* binds: a value the glue could not convert; i is the reason (2 or 4) */
enum {
	SL_ENC_UTF8 = 0,      /* TEXT binds: p holds n bytes of UTF-8 (the glue's ASCII strings) */
	SL_ENC_LATIN1 = 1,    /* n bytes of Latin-1 (a ByteString, ByteSymbol) */
	SL_ENC_UTF32 = 2      /* n 32-bit code points (a WideString, WideSymbol) */
};
typedef struct {
	int type;             /* SL_INTEGER, SL_FLOAT, SL_TEXT, SL_BLOB, SL_NULL (or SL_BAD for a bind) */
	int textClass;        /* rows: the SL_UTF8_* class of a TEXT, -1 in raw mode (a ByteArray) */
	int enc;              /* binds: SL_ENC_* of a TEXT */
	int64_t i;
	double d;
	const void *p;
	size_t n;             /* bytes; 32-bit units for SL_ENC_UTF32 */
	size_t chars;         /* rows: the characters of a TEXT (SL_UTF8_* counting) */
} sl_value;

/* The plugin's prepare flags (SPEC 3.7), mapped to SQLITE_PREPARE_* */
enum { SL_PREPARE_PERSISTENT = 1, SL_PREPARE_NO_VTAB = 2, SL_PREPARE_FROM_DDL = 4, SL_PREPARE_ALL = 7 };

/* Prepares the statement at sql[from, len): a statement handle; 0 when the
   rest holds no statement; SQLite's code; SL_TIMEOUT (the schema load ran
   past timeoutMs, 0 = none); SL_TABLE_FULL; SL_BACKUP_DESTINATION; SL_E_*.
   *tail is the byte offset (from sql) where the next statement starts,
   *errOffset the byte offset of an error (from sql; -1 none); info[2..5]
   get the column count, the parameter count, read-only and isexplain
   (info[0], [1], [6], [7] are 0: the glue writes the offsets in its unit).
   The SQL is copied by SQLite.  A 0 byte ends the SQL for SQLite (the glue
   refuses it before, CS-M14). */
SL_API int64_t sl_prepare(int64_t db, const uint8_t *sql, size_t len, size_t from, uint32_t flags,
                          uint32_t timeoutMs, size_t *tail, int64_t *errOffset, uint32_t info[8]);

typedef struct {
	uint32_t columns;     /* sqlite3_column_count: the count the next rows use */
	uint32_t parameters;
	int busy, readOnly, isExplain;
} sl_stmt_info_t;
SL_API int sl_statement_info(int64_t stmt, sl_stmt_info_t *out);   /* 0 or SL_E_* */
enum { SL_STMT_SQL = 0, SL_STMT_COLUMN_NAME = 1, SL_STMT_DECLTYPE = 2, SL_STMT_PARAMETER_NAME = 3 };
/* UTF-8 owned by SQLite, valid until the statement's next call; NULL for
   none (an expression's declared type, an anonymous parameter, an index
   out of range; a column name only without memory).  Parameter indices
   are 1-based, column indices 0-based. */
SL_API const char *sl_statement_text(int64_t stmt, int what, int index, size_t *bytes);
/* sqlite3_expanded_sql (free it with sl_free), NULL when SQLite cannot */
SL_API char *sl_expanded_sql(int64_t stmt, size_t *bytes);
SL_API void sl_free(void *p);
/* C memory for the glue (SPEC 3.9: from SQLite's allocator, counted by the
   hard heap limit; the glue never calls malloc, rule R1): NULL when there
   is none; give it back with sl_free */
SL_API void *sl_alloc(size_t n);
/* A NUL-terminated UTF-8 copy of n units of text (SL_ENC_UTF8: bytes
   copied as they are; SL_ENC_LATIN1: Latin-1 bytes; SL_ENC_UTF32: code
   points) in *out (sl_free it), *bytes without the NUL: 0, SL_BAD_VALUE (a
   surrogate or a value above 0x10FFFF), SQLITE_NOMEM (7) or SL_E_OPTION */
SL_API int sl_text_utf8(const void *units, size_t n, int enc, uint8_t **out, size_t *bytes);

/* Starts a bind: the statement is reset, its bindings cleared, its
   pending row and rows of this execution dropped, its execution counter
   incremented (SPEC 3.7).  0, SL_BACKUP_DESTINATION, or SL_E_OPTION when
   count is not the parameter count. */
SL_API int sl_bind_start(int64_t stmt, int count);
/* Binds parameter index (1-based) as SPEC 3.12: kind 0 by the value's
   type, kind 1 an SL_BLOB bound as TEXT after UTF-8 validation.  0, SQLite's
   code (25 RANGE, 18 TOOBIG, 7 NOMEM), SL_BAD_VALUE (*reason 2 an integer
   outside int64, 3 NaN, 4 a code point not representable in UTF-8) or
   SL_BAD_UTF8 (*reason 5).  On any answer but 0 the statement is reset and
   its bindings are cleared (nothing stays bound).  Text the engine
   re-encodes goes to SQLite in a buffer SQLite owns from the call on. */
SL_API int sl_bind(int64_t stmt, int index, const sl_value *v, int kind, int *reason);

/* The rows of one fetch call (SPEC 3.10.6) */
enum { SL_TEXT_REPLACE = 0, SL_TEXT_STRICT = 1, SL_TEXT_RAW = 2 };
typedef struct {
	uint32_t maxRows;     /* 1..4096 */
	uint64_t byteCap;     /* 0: the default, 1 MiB */
	uint32_t sliceMs;     /* 0: none; UINT32_MAX: the platform default */
	uint32_t timeoutMs;   /* the remaining time of this execution; 0: none */
	uint32_t textMode;    /* SL_TEXT_* */
	uint32_t execution;   /* 0, or the execution the cursor started with */
} sl_limits;
enum {
	SL_FETCH_SLICE = 1, SL_FETCH_BYTE_CAP = 2, SL_FETCH_MAX_ROWS = 4, SL_FETCH_PENDING = 8,
	SL_FETCH_DEADLINE = 16, SL_FETCH_ALLOCATION = 32, SL_FETCH_REPLACED = 64, SL_FETCH_RESET = 128,
	SL_FETCH_BUSY_AFTER_ROWS = 256, SL_FETCH_USER = 512 /* reserved: no signal handler, section 10 */
};
typedef struct {
	uint32_t rows;                 /* header [0] */
	uint32_t flags;                /* [1] SL_FETCH_* */
	uint64_t elapsedUs;            /* [2] (with the time of failed attempts, R12) */
	uint64_t bytes;                /* [3] */
	int autocommitBefore;          /* [4] */
	int autocommitAfter;           /* [5] */
	uint32_t utf8Column;           /* [6] 1-based, strict mode */
	uint32_t callbacks;            /* [7] progress callbacks in this call */
	uint32_t execution;            /* [8] never 0 */
} sl_fetch_result;
/* The sink stores one row (ncols values, valid during the call only):
   0 stored, 1 no object memory (nothing of the row stored; the row stays
   pending), SL_SINK_NO_BUFFER no C buffer from SQLite's heap (nothing
   stored; the statement is reset and the call answers 7) */
#define SL_SINK_NO_BUFFER 2
typedef int (*sl_row_sink)(void *ctx, const sl_value *row, uint32_t ncols);
/* Steps the statement and hands each row to sink, until DONE, an error,
   maxRows rows, the byte cap or the time slice (between rows).  Answers
   SQLITE_ROW (k >= 1, more may follow), SQLITE_DONE (the statement was
   reset), SL_TIMEOUT, SL_NEED_GC (k >= 1, a row pending), SL_BAD_UTF8,
   SL_BACKUP_DESTINATION, SL_COLUMNS_CHANGED (the row pending, the new
   column count in sl_statement_info), SL_STALE_CURSOR, SQLite's BUSY and
   LOCKED codes (not reset), 7 for a TEXT or BLOB SQLite could not convert
   or a buffer of the plugin's own that SQLite's heap refused (reset),
   another SQLite code (reset); SL_E_NOMEM when the sink refused the first
   row (pending; the call may be repeated); SL_E_* for misuse. */
SL_API int sl_fetch(int64_t stmt, const sl_limits *lim, sl_row_sink sink, void *ctx, sl_fetch_result *out);
SL_API int sl_fetch_op(int64_t stmt, const sl_limits *lim, sl_row_sink sink, void *ctx, sl_fetch_result *out,
                       struct cbk_op *op);
/* sqlite3_reset's code (it repeats the last step's error), or
   SL_BACKUP_DESTINATION; clears the pending row, increments the execution;
   with clear also sqlite3_clear_bindings */
SL_API int sl_reset(int64_t stmt, int clear);
/* the column count of the next rows (the values array of a fetch holds
   maxRows times it), or SL_E_* */
SL_API int64_t sl_statement_columns(int64_t stmt);

/*** Callbacks into the image (Phase 2 SPEC 4.5; slCallback.c) ***/

/* A prepare or a fetch that may call back runs as an operation of the
   callback kit (plugins/CallbackKit/include/cbk.h): on a stack of its own,
   from which the engine's callbacks (the image's functions, aggregates,
   collations, authorizer and progress block) ask the image with cbk_call.
   The glue starts it for a connection that calls back (sl_calls_back) and
   passes it as op; NULL is today's call.  While an operation is live its
   statement and its connection are busy (R-K6: SL_E_BUSY for reset, bind,
   another fetch of the statement, release, release-all).  A callback that
   runs outside an operation (a non-kit call on such a connection, a
   changeset apply, a blob open) cannot ask the image: a function answers an
   error, an aggregate's final NULL, a collation 0 and stops the statement,
   the authorizer SQLITE_DENY, the progress block is skipped.  (struct
   cbk_op is declared at the top of this file.) */

enum { SL_FUNC_SCALAR = 0, SL_FUNC_AGGREGATE = 1, SL_FUNC_WINDOW = 2 };
enum { SL_FUNC_DETERMINISTIC = 1, SL_FUNC_INNOCUOUS = 2, SL_FUNC_FLAGS = 3 };
/* The first value of an aggregate's request: {what. group id. arguments...};
   the group id is the int64 >= 1 the engine keeps in the group's
   sqlite3_aggregate_context (0 for a final or value of a group that saw no
   row) */
enum { SL_AGG_STEP = 1, SL_AGG_FINAL = 2, SL_AGG_VALUE = 3, SL_AGG_INVERSE = 4 };
/* The image's answer of an authorizer request */
enum { SL_AUTH_OK = 0, SL_AUTH_DENY = 1, SL_AUTH_IGNORE = 2 };

/* sqlite3_create_function_v2 (scalar, aggregate) or
   sqlite3_create_window_function (window) of name (UTF-8, NUL-terminated)
   with nArg arguments (-1: any) and flags SL_FUNC_* on db, calling the
   image's block at registry index tag (>= 1); tag 0 removes the function
   (every kind).  SQLITE_UTF8, SQLITE_DIRECTONLY unless INNOCUOUS (DC-28).
   SQLite's code, or SL_E_OPTION (kind, flags, nArg outside -1..1000, tag
   < 0) or SL_E_*.  The connection calls back from then on. */
SL_API int sl_create_function(int64_t db, const char *name, int nArg, uint32_t flags, int kind, int32_t tag);
/* sqlite3_create_collation_v2 of name, SQLITE_UTF8; tag 0 removes it */
SL_API int sl_create_collation(int64_t db, const char *name, int32_t tag);
/* The image's authorizer, after the plugin's own (tag 0: none); 0 or SL_E_* */
SL_API int sl_set_authorizer(int64_t db, int32_t tag);
/* The image's progress block, at most once per periodMs (1 .. 2^31 - 1) of
   SQLite time during an operation (tag 0: none); 0 or SL_E_* */
SL_API int sl_set_progress(int64_t db, uint32_t periodMs, int32_t tag);
/* 1 when h is a connection, or a statement of a connection, that calls
   back; 0 otherwise (also for a stale or wrong handle) */
SL_API int sl_calls_back(int64_t h);
/* sl_prepare and sl_fetch as a kit operation (op not NULL); sql must be C
   memory (R-K4).  sl_prepare and sl_fetch are these with NULL.  With op:
   the fetch's timeout excludes the time spent in the image, its time slice
   does not (DC-31), and out->elapsedUs is the time spent in SQLite when the
   call has a deadline or a progress block (the image's time is measured only
   then), else the wall time, the image's blocks included. */
SL_API int64_t sl_prepare_op(int64_t db, const uint8_t *sql, size_t len, size_t from, uint32_t flags,
                             uint32_t timeoutMs, size_t *tail, int64_t *errOffset, uint32_t info[8],
                             struct cbk_op *op);


/*** Backups, blobs, images (SPEC 3.10.7; slBlob.c) ***/

/* Bytes the engine hands to the glue: p[0, n) valid until the next engine
   call; `owned' (not NULL) must be given back with sl_bytes_free once the
   glue has copied them (a failed copy may simply call again: every call
   that answers bytes is stateless, R12) */
typedef struct {
	const uint8_t *p;
	size_t n;
	void *owned;
} sl_bytes;
SL_API void sl_bytes_free(sl_bytes *b);

/* A backup of src's schema sName into dst's schema dName: a backup handle
   (parents dst and src); SQLite's code (its message is dst's last error);
   SL_TABLE_FULL; SL_BACKUP_DESTINATION when either connection is already
   the destination of a live backup; SL_E_OPTION when dst and src are the
   same connection.  While the backup is live, dst refuses every call that
   runs SQL or SQLite I/O with SL_BACKUP_DESTINATION (CS-M1); a backup is
   no longer live once a step answered DONE or a fatal error (SQLite then
   never touches dst again), or once it is released. */
SL_API int64_t sl_backup_init(int64_t dst, const char *dName, int64_t src, const char *sName);
typedef struct {
	int64_t remaining;      /* sqlite3_backup_remaining */
	int64_t pageCount;      /* sqlite3_backup_pagecount */
	uint64_t elapsedUs;
} sl_backup_info;
/* sqlite3_backup_step of 1..1024 pages (else SL_E_OPTION): 0 more to copy,
   101 DONE, 5 or 6 (retry later), another code */
SL_API int sl_backup_step(int64_t backup, int64_t pages, sl_backup_info *out);

/* sqlite3_blob_open: a blob handle (parent db), SQLite's code, SL_TABLE_FULL
   or SL_BACKUP_DESTINATION */
SL_API int64_t sl_blob_open(int64_t db, const char *schema, const char *table, const char *column, int64_t rowid,
                            int writable);
/* sqlite3_blob_read and _write of count bytes at offset: SQLite's code (1
   past the end, 4 when the row changed: the blob must then be released),
   SL_BACKUP_DESTINATION, or SL_E_RANGE when offset or count is negative or
   offset + count exceeds INT_MAX (the glue checks its ByteArray) */
SL_API int sl_blob_read(int64_t blob, int64_t offset, void *dst, int64_t count);
SL_API int sl_blob_write(int64_t blob, int64_t offset, const void *src, int64_t count);
/* reopen: sqlite3_blob_reopen(rowid) first (its code in *reopenCode, 0
   without); *bytes = sqlite3_blob_bytes; answers 0, SL_BACKUP_DESTINATION
   (for a reopen) or SL_E_* */
SL_API int sl_blob_info(int64_t blob, int reopen, int64_t rowid, int *reopenCode, int64_t *bytes);

/* The image of a schema (sqlite3_serialize): first without a copy (the live
   buffer of a deserialized, memdb database), else a copy owned by out.  0,
   SQLITE_NOMEM, SQLITE_ERROR (no such schema), SL_BACKUP_DESTINATION */
SL_API int sl_serialize(int64_t db, const char *schema, sl_bytes *out);
/* Replaces schema (main or an attached one) by a copy of p[0, n) in memory
   (FREEONCLOSE | RESIZEABLE, + READONLY): sqlite3_deserialize's code
   (SQLite owns the copy whatever it answers), SQLITE_ERROR for temp or a
   schema the connection does not have (SQLite is not called), SQLITE_NOMEM,
   SL_BACKUP_DESTINATION */
SL_API int sl_deserialize(int64_t db, const char *schema, const uint8_t *p, size_t n, int readOnly);


/*** Sessions and changesets (SPEC 3.10.8, 3.12; slSession.c) ***/

/* A session on db's schema (parent db; changeset_size enabled): a session
   handle, SQLite's code, SL_TABLE_FULL or SL_BACKUP_DESTINATION */
SL_API int64_t sl_session_create(int64_t db, const char *schema);
/* sqlite3session_attach (table NULL: every table) */
SL_API int sl_session_attach(int64_t session, const char *table);
typedef struct {
	int enabled, indirect, isEmpty;
	int64_t memoryUsed, changesetSize;
} sl_session_info;
/* enable and indirect: -1 query, 0, 1 (else SL_E_OPTION); 0 or SL_E_* */
SL_API int sl_session_config(int64_t session, int enable, int indirect, sl_session_info *out);
/* the session's changeset (or patchset): 0 and the bytes, SQLite's code,
   SL_BACKUP_DESTINATION */
SL_API int sl_session_changeset(int64_t session, int patchset, sl_bytes *out);
/* sqlite3changeset_invert: 0 and the bytes, or SQLite's code (a patchset
   cannot be inverted: 11) */
SL_API int sl_changeset_invert(const uint8_t *p, size_t n, sl_bytes *out);
/* a changegroup of count inputs (each a changeset, or each a patchset when
   patchset is 1: an input of the other kind answers SQLITE_ERROR): 0 and
   the combined bytes, or SQLite's code */
SL_API int sl_changeset_combine(const sl_bytes *inputs, size_t count, int patchset, sl_bytes *out);

enum { SL_OP_INSERT = 1, SL_OP_UPDATE = 2, SL_OP_DELETE = 3 };
enum { SL_VALUE_OLD = 1, SL_VALUE_NEW = 2 };     /* the bits of sl_change.present[i] */
typedef struct {
	const char *table;
	size_t tableBytes;
	int op;                       /* SL_OP_* */
	int indirect;
	uint32_t ncols;
	const sl_value *oldValues;    /* ncols values; an absent one is SL_NULL with its bit clear */
	const sl_value *newValues;
	const uint8_t *present;       /* ncols bytes of SL_VALUE_* bits */
} sl_change;
/* 0 stored, 1 no memory */
typedef int (*sl_change_sink)(void *ctx, const sl_change *change);
/* Decodes every change of a changeset or patchset, in order, into sink:
   0, SQLite's code (a corrupt input: 11), SL_E_NOMEM (the sink refused;
   stateless: the call may be repeated), SL_E_* */
SL_API int sl_changeset_decode(const uint8_t *p, size_t n, sl_change_sink sink, void *ctx);

/* apply flags (SQLITE_CHANGESETAPPLY_*), policies, conflict types */
enum { SL_APPLY_NOSAVEPOINT = 1, SL_APPLY_INVERT = 2, SL_APPLY_IGNORENOOP = 4, SL_APPLY_FKNOACTION = 8,
       SL_APPLY_ALL = 15 };
enum { SL_POLICY_OMIT = 0, SL_POLICY_REPLACE = 1, SL_POLICY_ABORT = 2 };
enum { SL_CONFLICT_DATA = 1, SL_CONFLICT_NOTFOUND = 2, SL_CONFLICT_CONFLICT = 3, SL_CONFLICT_CONSTRAINT = 4,
       SL_CONFLICT_FOREIGN_KEY = 5 };
/* the header flags of an apply */
enum { SL_APPLIED_LOG_FULL = 1, SL_APPLIED_LOG_NOMEM = 2, SL_APPLIED_DEADLINE = 4,
       SL_APPLIED_USER = 8 /* reserved: no signal handler, section 10 */ };
/* logs one conflict (op SL_OP_*, 0 and table "" for a FOREIGN_KEY
   conflict, which names no row): 0 stored, 1 the log is full, 2 no memory
   (logging stops, the apply goes on) */
typedef int (*sl_conflict_log)(void *ctx, int type, int op, const char *table, size_t tableBytes);
typedef struct {
	uint64_t conflicts, logged, elapsedUs;
	uint32_t flags;               /* SL_APPLIED_* */
	int autocommitBefore, autocommitAfter;
} sl_apply_result;
/* sqlite3changeset_apply_v2 on db: tables NULL (every table) or count
   names (xFilter, compared as SQLite compares names); policy[1..5] for the
   conflict types (SL_POLICY_*; REPLACE only for DATA and CONFLICT, else
   SL_E_OPTION before anything runs); flags SL_APPLY_*; the deadline of
   timeoutMs (0 none) bounds it through the progress handler.  Answers
   SQLite's code (0, 4 when the policy aborted), SL_TIMEOUT (nothing is
   left of the apply), SL_BACKUP_DESTINATION or SL_E_*. */
SL_API int sl_changeset_apply(int64_t db, const uint8_t *p, size_t n, const char *const *tables, size_t count,
                              const uint8_t policy[6], uint32_t flags, uint32_t timeoutMs, sl_conflict_log log,
                              void *ctx, sl_apply_result *out);


/*** UTF-8 (SPEC 3.11): validity is Unicode's Table 3-7 (no overlong forms,
     no surrogates, nothing above U+10FFFF, no truncated sequence); each
     byte of an invalid sequence decodes to one U+FFFD and counts as one
     character.  Pure functions: no handle, no state. ***/

enum {
	SL_UTF8_ASCII = 0,      /* every byte < 0x80 */
	SL_UTF8_LATIN1 = 1,     /* valid, every code point <= 0xFF */
	SL_UTF8_WIDE = 2,       /* valid, a code point > 0xFF */
	SL_UTF8_INVALID = 3     /* invalid bytes (each a U+FFFD: wide) */
};
typedef struct {
	size_t chars;           /* characters as the decoder counts them */
	size_t invalid;         /* bytes replaced by U+FFFD */
} sl_utf8_scan_t;
SL_API int sl_utf8_scan(const uint8_t *p, size_t n, sl_utf8_scan_t *out);       /* the class */
/* the decoders answer the characters written; decode_latin1 only for the
   classes ASCII and LATIN1, decode_wide for any */
SL_API size_t sl_utf8_decode_latin1(const uint8_t *p, size_t n, uint8_t *dst);
SL_API size_t sl_utf8_decode_wide(const uint8_t *p, size_t n, uint32_t *dst);
/* bytes of the UTF-8 encoding of n Latin-1 characters, and the encoding */
SL_API size_t sl_utf8_size_latin1(const uint8_t *s, size_t n);
SL_API size_t sl_utf8_encode_latin1(const uint8_t *s, size_t n, uint8_t *dst);
/* bytes of the UTF-8 encoding of n code points, or -1 when one is a
   surrogate or above 0x10FFFF (*bad gets its index); then the encoding */
SL_API int64_t sl_utf8_size_wide(const uint32_t *s, size_t n, size_t *bad);
SL_API size_t sl_utf8_encode_wide(const uint32_t *s, size_t n, uint8_t *dst);
/* the index of the first byte of the first invalid sequence, n when valid */
SL_API size_t sl_utf8_validate(const uint8_t *p, size_t n);
/* the characters whose first byte is in [a, b) when decoding from a (the
   last sequence may end after b); the caller checks a <= b <= n */
SL_API size_t sl_utf8_count(const uint8_t *p, size_t n, size_t a, size_t b);

#ifdef SL_TESTING
/* Test builds only (-DSL_TESTING; the VM build never defines it) */
SL_API void sl_test_force_alloc_failure(int n, int sticky);   /* the n-th next SQLite allocation fails (0: none);
                                                                 sticky: every one after it too */
SL_API unsigned sl_test_reentrancy_check(void);               /* nested engine calls seen */
SL_API void sl_test_clock_offset(int64_t us);                 /* added to the engine's clock */
SL_API void sl_test_set_max_handles(uint32_t n);              /* 0 restores 2^20 */
SL_API void *sl_test_raw(int64_t h);                          /* the sqlite3 or sqlite3_* object of a live handle */
/* adopts a raw SQLite object into the table as a child of parentA (and of
   parentB, a backup's source): a handle, or SL_E_* / SL_TABLE_FULL */
SL_API int64_t sl_test_adopt(int kind, void *object, int64_t parentA, int64_t parentB);
SL_API uint32_t sl_test_table_size(void);
SL_API uint32_t sl_test_nonce(void);
SL_API unsigned sl_test_null_conversions(void);               /* rows refused for a NULL TEXT/BLOB (CS-M7) */
SL_API unsigned sl_test_interrupts(void);                     /* sqlite3_interrupt calls of slCallback.c */
SL_API uint32_t sl_test_live_ops(void);                       /* kit operations live in the engine */
#endif


#endif /* SL_ENGINE_H */
