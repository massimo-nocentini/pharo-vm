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

/* Misuse, mapped by the glue to primitive failures (SPEC 3.2) */
enum {
	SL_E_NOTFOUND = -1001,  /* stale, freed or forged handle -> PrimErrNotFound */
	SL_E_KIND = -1002,      /* a handle of another kind -> PrimErrBadArgument */
	SL_E_RANGE = -1003,     /* an offset or count out of range -> PrimErrBadIndex */
	SL_E_OPTION = -1004,    /* an option bit or a number out of range -> PrimErrBadArgument */
	SL_E_BUFFER = -1005,    /* a destination too small -> PrimErrBadArgument */
	SL_E_ALIAS = -1006      /* an output that is also an input -> PrimErrBadArgument */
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

/* The plugin's db-config indices (SPEC 3.10.3), mapped by name in slConn.c */
enum {
	SL_CONFIG_ENABLE_FKEY = 0, SL_CONFIG_ENABLE_TRIGGER = 1, SL_CONFIG_ENABLE_VIEW = 2,
	SL_CONFIG_DEFENSIVE = 3, SL_CONFIG_TRUSTED_SCHEMA = 4, SL_CONFIG_ENABLE_ATTACH_CREATE = 5,
	SL_CONFIG_ENABLE_ATTACH_WRITE = 6, SL_CONFIG_FP_DIGITS = 7, SL_CONFIG_ENABLE_COMMENTS = 8,
	SL_CONFIG_COUNT = 9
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
   SPEC 3.5), 0 otherwise: never an error, for any value */
SL_API int sl_release(int64_t h);

/* Closes every connection (with its cascade) and draws a new nonce, so that
   every handle is stale afterwards; answers the connections closed */
SL_API int sl_release_all(void);

/* 0 when h is a live handle of that kind, else SL_E_KIND or SL_E_NOTFOUND */
SL_API int sl_check(int64_t h, int kind);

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
   a value above the cap of SPEC 2.5 is clamped to it (in 64 bits) */
SL_API int64_t sl_set_limit(int64_t db, int index, int64_t value);

/* The value in effect of db-config `option' (SL_CONFIG_*); value < 0 only
   queries; the switches take 0 or 1, FP_DIGITS 4..23 (else SL_E_OPTION) */
SL_API int64_t sl_db_config(int64_t db, int option, int64_t value);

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
#endif


#endif /* SL_ENGINE_H */
