/* slPrivate.h -- declarations shared by the engine files of the SQLitePlugin
 * (src/engine/sl*.c).  The only header of the plugin that includes sqlite3.h
 * (rule R2): the amalgamation directory comes first on the include path
 * (cmake/sqlite.cmake), with the compile options of pharo_sqlite, so the
 * engine sees the API sqlite3.c was compiled with.
 *
 * Every identifier here is hidden (SL_API) and starts with sl_ / SL_.
 */

#ifndef SL_PRIVATE_H
#define SL_PRIVATE_H

#include "slEngine.h"
#include "sqlite3.h"

/* Defaults and caps per platform (SPEC 2.5, 3.8, 3.9, 3.10.1; section 10).
   COLUMN and TRIGGER_DEPTH bound C recursions that EXPR_DEPTH does not: a
   chain of distinct triggers or of foreign-key actions compiles one nested
   Parse per level (codeRowTrigger), and a chain of virtual generated
   columns codes every earlier column inside the next.  The two nest in each
   other and in a view chain at EXPR_DEPTH, so the caps are chosen for the
   three together: natively 399 triggers + 600 columns + 998 views peaked at
   1.56 MB of a 2 MiB thread (tests/stacktest.c); on WebAssembly 199 + 300
   + 248 fit in node --liftoff-only --stack-size=650, leaving 250 KB of the
   900 KB model to the VM's own frames. */
#define SL_PROGRESS_PERIOD    1000                       /* VM opcodes per progress callback */
#define SL_DEFAULT_ROWS       256u
#define SL_MAX_ROWS           4096u
#define SL_DEFAULT_BYTE_CAP   (UINT64_C(1) << 20)
#define SL_MAX_HANDLES        (UINT64_C(1) << 20)
#ifdef __EMSCRIPTEN__
# define SL_PLATFORM          "emscripten"
# define SL_TIME_SLICE_MS     20u
# define SL_HEAP_CAP          (INT64_C(64) << 20)        /* the C heap never shrinks there */
# define SL_CAP_LENGTH        (INT64_C(32) << 20)
# define SL_CAP_SQL_LENGTH    (INT64_C(4) << 20)
# define SL_CAP_EXPR_DEPTH    INT64_C(250)               /* 998 chained views need 800-850 KB of V8 stack */
# define SL_CAP_LIKE_PATTERN  INT64_C(100)               /* section 10, Q6 */
# define SL_CAP_COLUMN        INT64_C(300)               /* a generated-column chain of 854 overflowed 900 KB */
# define SL_CAP_TRIGGER_DEPTH INT64_C(200)               /* a chain of 916 triggers overflowed 900 KB */
#else
# define SL_PLATFORM          "native"
# define SL_TIME_SLICE_MS     50u
# define SL_HEAP_CAP          (INT64_C(1) << 30)
# define SL_CAP_LENGTH        (INT64_C(256) << 20)
# define SL_CAP_SQL_LENGTH    (INT64_C(16) << 20)
# define SL_CAP_EXPR_DEPTH    INT64_C(1000)
# define SL_CAP_LIKE_PATTERN  INT64_C(200)               /* section 10, Q6 */
# define SL_CAP_COLUMN        INT64_C(600)               /* a generated-column chain of 1920 overflowed 2 MiB */
# define SL_CAP_TRIGGER_DEPTH INT64_C(400)               /* with COLUMN, nested in each other and in a view chain */
#endif

/* One row per plugin limit index (slEngine.h): SQLite's SQLITE_LIMIT_*, the
   cap the plugin clamps every value to, and the value set at every open
   (the cap, but ATTACHED 0: hardening, SPEC 3.6).  Defined in slConn.c. */
typedef struct {
	int sqliteId;
	int64_t cap;
	int64_t atOpen;
} sl_limit_row;
SL_API extern const sl_limit_row sl_limit_table[SL_LIMIT_COUNT];

/* The host given to sl_init (SL_HOST_*) */
SL_API extern int sl_host;

/* The engine's statistics (slEngine.h SL_STAT_*; the live counts and the
   memory slots are computed when read) */
SL_API extern uint64_t sl_stat[SL_STAT_SLOTS];

/* Test builds count engine calls that nest (SPEC 3.4: single-threaded by
   contract, the progress handler excepted) */
#ifdef SL_TESTING
SL_API extern unsigned sl_depth, sl_nested;
# define SL_ENTER() do { if (sl_depth++ != 0) { sl_nested++; } } while (0)
# define SL_LEAVE() do { sl_depth--; } while (0)
#else
# define SL_ENTER() do { } while (0)
# define SL_LEAVE() do { } while (0)
#endif


/*** The per-connection block (SPEC 3.3, CS-M3) ***/

/* Allocated with sqlite3_malloc64 at open, never moved, freed after
   sqlite3_close.  The busy and progress handlers and the authorizer get a
   pointer to it, never a pointer into the handle table (which moves when it
   grows). */
typedef struct {
	sqlite3 *db;
	int64_t deadlineUs;          /* 0: no deadline armed */
	int deadlineFired;           /* the progress handler stopped a statement */
	uint32_t callbacks;          /* progress callbacks since the call was armed */
	int64_t current;             /* the statement being fetched (0 none) */
	uint32_t live[SL_KINDS];     /* live children by kind */
	uint32_t backupDestinations; /* live backups writing into this connection */
	int uri;                     /* opened with SL_OPEN_URI */
	int64_t attached;            /* the plugin's ATTACHED limit (0 at open: no ATTACH of a file), never above
	                                attachGrant; SQLite's own limit is max(1, attached), see slConn.c */
	int64_t attachGrant;         /* SL_CONFIG_ALLOW_ATTACH (0 at open): the authorizer refuses ATTACH of a
	                                file while it is 0, whatever the limit */
	uint32_t index;              /* its slot */
	int internalAttach;          /* sl_deserialize's own ATTACH is running (the authorizer allows it) */
	/* Callbacks into the image (Phase 2 SPEC 4.5; slCallback.c).  callsBack
	   is set, for good, by the first block the image registers (a function,
	   an aggregate, a collation, the authorizer, the progress block): only
	   then do prepare and step take the kit path (DC-6).  The fields from
	   op to zeroCompares are the state of the call that runs SQLite now;
	   each callback saves them, clears them while the image runs (a nested
	   statement arms its own) and restores them when it answers: the
	   deadline stack of DC-30, one frame per pending callback, on the
	   operations' own stacks. */
	int callsBack;
	struct cbk_op *op;           /* the kit operation running SQLite on this connection now, or NULL */
	uint32_t textMode;           /* SL_TEXT_* of the fetch: how text arguments reach the image */
	int64_t imageUs;             /* time spent in the image since sl_arm, when timed (DC-31) */
	int64_t armedUs;             /* when sl_arm ran (0: not read) */
	int64_t progressDueUs;       /* when the progress block runs next (0: never) */
	int abortRequested;          /* a collation could not answer: the progress handler stops the statement */
	int userInterrupted;         /* the progress block answered false */
	uint32_t zeroCompares;       /* comparisons answered 0 since the last progress callback, after an abort */
	int interruptSent;           /* sqlite3_interrupt was called for this call (the sorter) */
	int resetting;               /* the fetch resets its statement: an aggregate's final answers NULL (A3) */
	/* not saved by callbacks */
	uint32_t liveOps;            /* kit operations live on this connection (R-K6: no close) */
	uint32_t restricted;         /* authorizer or progress blocks running: the connection is not used (SQLite's rule) */
	int32_t authorizerTag;       /* the image's registry index of the authorizer block, 0 none */
	int32_t progressTag;         /* of the progress block, 0 none */
	int64_t progressPeriodUs;
	int64_t nextAggregateId;     /* the last id given to an aggregate's group */
	int poisoned;                /* a collation failed during a write: no COMMIT until the transaction ends */
	int collationRefused;        /* a collation of the image was asked outside an operation (a session's
	                                changeset, a changeset apply): it answered 0 (slSession.c undoes the call) */
} sl_conn;


/*** The handle table (slTable.c, SPEC 3.3) ***/

typedef struct {
	void *obj;                   /* sl_conn for a connection, else the SQLite object */
	uint32_t generation;         /* 20 bits, never 0 */
	uint8_t kind;
	uint8_t live;
	/* links: slot index + 1, 0 = none.  A child is on its parent A's list
	   through nextA/prevA and, for a backup, on its source's (parent B's)
	   list through nextB/prevB. */
	uint32_t parentA, parentB;
	uint32_t firstChild;
	uint32_t nextA, prevA, nextB, prevB;
	uint32_t nextFree;
	/* per-statement state (SPEC 3.7; slStmt.c) */
	uint32_t ncols;
	uint32_t execution;          /* incremented at every reset and bind, never 0 */
	int reprepares;              /* the last SQLITE_STMTSTATUS_REPREPARE */
	uint8_t pending;             /* a stepped row not delivered yet */
	uint64_t columnsHash;        /* of the column names and declared types */
	uint64_t rowsThisExecution;
	uint64_t carriedUs;          /* time of failed attempts (R12) */
	uint8_t opLive;              /* a kit operation steps it (R-K6: no reset, bind, step or release) */
	/* per-backup state (slBlob.c) */
	uint8_t finished;            /* a step answered DONE or a fatal error: sqlite3_backup_finish was
	                                called (obj is NULL), no longer counted by its destination's
	                                backupDestinations; later steps answer the three values below */
	int backupCode;
	int64_t backupRemaining, backupPages;
} sl_slot;

SL_API extern sl_slot *sl_slots;
SL_API extern uint32_t sl_slot_count;

SL_API void sl_table_init(uint64_t seed);
SL_API void sl_table_free(void);
SL_API void sl_table_new_nonce(void);
SL_API uint32_t sl_table_nonce(void);
SL_API int sl_table_reserve(void);           /* 0, SL_TABLE_FULL or SQLITE_NOMEM */
/* a new handle of `kind' for obj (parents: slot index + 1, or 0), after a
   successful sl_table_reserve; never fails then */
SL_API int64_t sl_slot_new(int kind, void *obj, uint32_t parentA, uint32_t parentB);
/* the slot index of a live handle of `kind', or SL_E_KIND / SL_E_NOTFOUND */
SL_API int64_t sl_slot_find(int64_t h, int kind);
SL_API int64_t sl_slot_find_any(int64_t h);  /* any kind */
SL_API void sl_slot_free(uint32_t index);    /* unlinks; the object is released already */
SL_API uint32_t sl_child_first(uint32_t index);
SL_API uint32_t sl_child_next(uint32_t index, uint32_t child);   /* children: index + 1, 0 = end */
SL_API uint64_t sl_random(void);


/*** Connections (slConn.c) ***/

/* the sl_conn of a live connection handle, or NULL with *err set */
SL_API sl_conn *sl_conn_find(int64_t db, int *err);
SL_API sl_conn *sl_conn_of(uint32_t index);       /* the connection slot of a child's parent A */
SL_API void sl_release_index(uint32_t index);     /* any kind: the object, then the slot */
SL_API int sl_vfs_allowed(const char *name, size_t length);   /* 1 for the VFS names of SPEC 3.6 */
SL_API int sl_progress(void *conn);
SL_API int sl_busy(void *conn, int count);
SL_API void sl_arm(sl_conn *c, int64_t stmt, uint32_t timeoutMs);
SL_API void sl_disarm(sl_conn *c);
/* SL_E_BUSY while the image runs c's authorizer or progress block (SQLite:
   they must not use their connection), else 0 */
SL_API int sl_conn_restricted(const sl_conn *c);
/* the kit operations live in the engine (sl_release_all and the unload
   wait for none) */
SL_API extern uint32_t sl_live_ops;


/*** Statements (slStmt.c) ***/

/* a value as fetch delivers it in replace mode (NULL: an absent value, SL_NULL); 0, or 1 when SQLite
   could not give the text or blob (no memory) */
SL_API int sl_value_of(sqlite3_value *v, sl_value *out);

SL_API void sl_stmt_shutdown(void);               /* frees the row buffer */


/*** The authorizer and the SQL functions (slFunc.c, SPEC 3.15) ***/

SL_API int sl_authorize(void *conn, int action, const char *arg1, const char *arg2, const char *dbName,
                        const char *trigger);
SL_API int sl_uri_refused(const char *uri);       /* 1 when a file: URI sets a refused vfs= or nolock */
SL_API int sl_register_functions(sqlite3 *db);    /* instr, replace, unhex, trim/ltrim/rtrim(X,Y): SQLite's answers, fast */


/*** Callbacks into the image (slCallback.c, Phase 2 SPEC 4.5) ***/

/* the image's authorizer block after the C one (sl_authorize answered OK) */
SL_API int sl_cb_authorize(sl_conn *c, int action, const char *arg1, const char *arg2, const char *dbName,
                           const char *trigger);
/* the progress block, from sl_progress once its period of SQLite time is
   over: 1 to stop the statement */
SL_API int sl_cb_progress(sl_conn *c, int64_t now);
/* sqlite3_interrupt for a call stuck answering 0 to a failed collation,
   which happens where no opcode runs (the VDBE sorter) */
SL_API void sl_cb_zero_compares(sl_conn *c);
/* makes op (an operation of c: a prepare or a fetch) one of c's LIFO
   group of the kit: its nested operations on c close first */
SL_API void sl_cb_lifo(sl_conn *c, struct cbk_op *op);
/* 1 once op (not NULL) is aborting: the image closes it, and SQLite is
   unwound with abort answers */
SL_API int sl_cb_aborting(struct cbk_op *op);


/*** Typed configuration wrappers (slEngine.c, rule R10) ***/

SL_API int sl_db_config_int(sqlite3 *db, int op, int value, int *out);
SL_API int sl_session_config_int(sqlite3_session *session, int op, int *value);


/*** The clock (slClock.c) ***/

SL_API int64_t sl_clock_us(void);                 /* monotonic microseconds */

#endif /* SL_PRIVATE_H */
