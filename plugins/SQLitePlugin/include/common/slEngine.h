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

/* The connections, statements, blobs, backups, sessions and text helpers of
   SPEC 3.14 come with work packages 2 to 6. */

#endif /* SL_ENGINE_H */
