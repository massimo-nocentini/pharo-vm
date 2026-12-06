/* slStmt.c -- statements of the SQLitePlugin's engine (SPEC 3.7, 3.10.5,
 * 3.10.6, 3.12): prepare, statement info, bind, the fetch loop in batches,
 * reset.
 *
 * Prepare arms the connection's deadline for the call (a hostile file's
 * schema load runs inside prepare, CS-m7) and answers byte offsets; a
 * statement-less rest answers 0 and its tail.  The slot records the column
 * count, SQLite's re-prepare counter and a hash of the column names and
 * declared types.
 *
 * Fetch (the loop of SPEC 3.7): refused at once on the destination of a
 * live backup (-7, CS-M1) and for a cursor whose execution is not the
 * statement's (-10, CS-m5); otherwise the deadline is armed, a pending row
 * is delivered first, then the statement is stepped until DONE, an error,
 * maxRows rows, the byte cap or the time slice (checked between rows, so the
 * cursor stays resumable).  Every ROW is checked against the slot's column
 * count and re-prepare counter (CS-M2): SQLite re-prepares a statement after
 * a schema change and the columns follow the new schema, so a changed count
 * or changed names answer -8 with the row pending (a re-prepare with the
 * same names and types, e.g. after rebinding a LIKE pattern, is not a
 * change).  A TEXT or BLOB that SQLite cannot convert (NULL with NOMEM,
 * CS-M7) is not delivered: the statement is reset and the call answers 7;
 * so is a row for which SQLite's heap refuses a buffer of the plugin's own
 * (the engine's row values, or the glue's, whose sink answers
 * SL_SINK_NO_BUFFER), since a GC of object memory cannot help there.
 * When the sink cannot allocate, the row stays pending: the call answers
 * the k rows and -2 NEED_GC, or with k = 0 fails (SL_E_NOMEM) after keeping
 * the time spent (R12).  BUSY and LOCKED are not reset (stepping again
 * retries) and carry the flag "busy after rows" when rows of this execution
 * were delivered (CS-M8).  Every exit goes through the same end: the
 * deadline is disarmed, autocommit after the call and the elapsed time
 * recorded.
 *
 * Bind resets the statement first (sl_bind_start); text in Latin-1 or
 * UTF-32 is encoded into an sqlite3_malloc64 buffer that SQLite owns from
 * the call on, whatever it answers (rule R13, CS-M5); ASCII and UTF-8 are
 * bound with SQLITE_TRANSIENT (SQLite's copy is the only one).
 */

#include <string.h>

#include "slPrivate.h"

#define SL_SMALLINT_MIN (-(INT64_C(1) << 60))
#define SL_SMALLINT_MAX ((INT64_C(1) << 60) - 1)

#ifdef SL_TESTING
static unsigned nullConversions;

SL_API unsigned
sl_test_null_conversions(void)
{
	return nullConversions;
}
#endif

/* the values of one row, grown on demand, freed at shutdown */
static sl_value *rowValues;
static uint32_t rowCapacity;

SL_API void
sl_stmt_shutdown(void)
{
	sqlite3_free(rowValues);
	rowValues = NULL;
	rowCapacity = 0;
}

SL_API void
sl_free(void *p)
{
	sqlite3_free(p);
}

static uint64_t
fnv(uint64_t h, const char *s)
{
	if (s == NULL) {
		h ^= 0xFF;
		return h * UINT64_C(0x100000001b3);
	}
	for (; *s != 0; s++) {
		h ^= (unsigned char)*s;
		h *= UINT64_C(0x100000001b3);
	}
	return h * UINT64_C(0x100000001b3);      /* a separator between the strings */
}

/* a hash of the column names and declared types (the shape the image built
   its columns from) */
static uint64_t
columnsHash(sqlite3_stmt *st)
{
	uint64_t h = UINT64_C(0xcbf29ce484222325);
	int i, n = sqlite3_column_count(st);

	for (i = 0; i < n; i++) {
		h = fnv(h, sqlite3_column_name(st, i));
		h = fnv(h, sqlite3_column_decltype(st, i));
	}
	return h;
}

static void
nextExecution(sl_slot *s)
{
	s->execution = s->execution == UINT32_MAX ? 1 : s->execution + 1;
	s->pending = 0;
	s->rowsThisExecution = 0;
}

/* the slot index of a live statement and its connection, or SL_E_* */
static int64_t
findStatement(int64_t stmt, sl_conn **c)
{
	int64_t index = sl_slot_find(stmt, SL_KIND_STATEMENT);

	if (index >= 0) {
		*c = sl_conn_of((uint32_t)index);
	}
	return index;
}


/*** Prepare ***/

SL_API int64_t
sl_prepare(int64_t db, const uint8_t *sql, size_t len, size_t from, uint32_t flags, uint32_t timeoutMs, size_t *tail,
           int64_t *errOffset, uint32_t info[8])
{
	return sl_prepare_op(db, sql, len, from, flags, timeoutMs, tail, errOffset, info, NULL);
}

/* The prepare of a kit operation (op): the authorizer and the progress
   block may ask the image; the connection is busy meanwhile (R-K6).  The
   image may prepare other statements during a callback, which can take the
   table slot reserved before: it is reserved again after. */
static int64_t prepareOp(sl_conn *c, const uint8_t *sql, size_t len, size_t from, int sqlFlags, uint32_t timeoutMs,
                         size_t *tail, int64_t *errOffset, uint32_t info[8], struct cbk_op *op);

SL_API int64_t
sl_prepare_op(int64_t db, const uint8_t *sql, size_t len, size_t from, uint32_t flags, uint32_t timeoutMs,
              size_t *tail, int64_t *errOffset, uint32_t info[8], struct cbk_op *op)
{
	int err = 0, rc, sqlFlags;
	sl_conn *c;
	int64_t h;

	SL_ENTER();
	memset(info, 0, 8 * sizeof info[0]);
	*tail = len;
	*errOffset = -1;
	c = sl_conn_find(db, &err);
	if (c == NULL) {
		SL_LEAVE();
		return err;
	}
	if ((flags & ~(uint32_t)SL_PREPARE_ALL) != 0 || sql == NULL) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (from > len) {
		SL_LEAVE();
		return SL_E_RANGE;
	}
	if (c->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	if (len - from > (size_t)INT32_MAX) {
		SL_LEAVE();
		return SQLITE_TOOBIG;
	}
	if ((rc = sl_table_reserve()) != 0) {
		SL_LEAVE();
		return rc;
	}
	sqlFlags = ((flags & SL_PREPARE_PERSISTENT) != 0 ? SQLITE_PREPARE_PERSISTENT : 0)
	           | ((flags & SL_PREPARE_NO_VTAB) != 0 ? SQLITE_PREPARE_NO_VTAB : 0)
	           | ((flags & SL_PREPARE_FROM_DDL) != 0 ? SQLITE_PREPARE_FROM_DDL : 0);
	h = prepareOp(c, sql, len, from, sqlFlags, timeoutMs, tail, errOffset, info, op);
	SL_LEAVE();
	return h;
}

static int64_t
prepareOp(sl_conn *c, const uint8_t *sql, size_t len, size_t from, int sqlFlags, uint32_t timeoutMs, size_t *tail,
          int64_t *errOffset, uint32_t info[8], struct cbk_op *op)
{
	sqlite3_stmt *st = NULL;
	const char *tailPtr = NULL;
	struct cbk_op *outer = c->op;
	int64_t h;
	uint32_t index;
	int rc;

	if (op != NULL) {
		c->op = op;
		c->textMode = SL_TEXT_REPLACE;
		c->liveOps++;
		sl_live_ops++;
		sl_cb_lifo(c, op);
	}
	sl_arm(c, 0, timeoutMs);
	rc = sqlite3_prepare_v3(c->db, (const char *)sql + from, (int)(len - from), (unsigned)sqlFlags, &st, &tailPtr);
	if (op != NULL) {
		c->op = outer;
		c->liveOps--;
		sl_live_ops--;
		if (rc == SQLITE_OK && st != NULL && sl_cb_aborting(op)) {
			/* closed while it prepared (no path known: an aborted
			   authorizer denies, an aborted progress block interrupts): the
			   image never gets its handle */
			sqlite3_finalize(st);
			st = NULL;
			rc = SQLITE_ABORT;
		}
		if (rc == SQLITE_OK && st != NULL && (rc = sl_table_reserve()) != 0) {
			/* the image's own prepares took the slot (and the table cannot grow) */
			sl_disarm(c);
			sqlite3_finalize(st);
			*tail = len;
			return rc;
		}
	}
	sl_stat[SL_STAT_PREPARES]++;
	if (tailPtr != NULL) {
		*tail = (size_t)((const uint8_t *)tailPtr - sql);
	}
	if (rc != SQLITE_OK) {
		int fired = c->deadlineFired, offset = sqlite3_error_offset(c->db);

		sl_disarm(c);
		sqlite3_finalize(st);
		*tail = len;
		if (offset >= 0) {
			*errOffset = (int64_t)from + offset;
		}
		if ((rc & 0xFF) == SQLITE_INTERRUPT && fired) {
			sl_stat[SL_STAT_TIMEOUTS]++;
			rc = SL_TIMEOUT;
		}
		return rc;
	}
	sl_disarm(c);
	if (st == NULL) {     /* whitespace, comments, semicolons: nothing to run */
		return 0;
	}
	info[2] = (uint32_t)sqlite3_column_count(st);
	info[3] = (uint32_t)sqlite3_bind_parameter_count(st);
	info[4] = sqlite3_stmt_readonly(st) != 0;
	info[5] = (uint32_t)sqlite3_stmt_isexplain(st);
	h = sl_slot_new(SL_KIND_STATEMENT, st, c->index + 1, 0);
	index = (uint32_t)(h & 0xFFFFF);
	sl_slots[index].ncols = info[2];
	sl_slots[index].reprepares = sqlite3_stmt_status(st, SQLITE_STMTSTATUS_REPREPARE, 0);
	sl_slots[index].columnsHash = columnsHash(st);
	return h;
}


/*** Statement info ***/

SL_API int
sl_statement_info(int64_t stmt, sl_stmt_info_t *out)
{
	sl_conn *c = NULL;
	int64_t index = findStatement(stmt, &c);
	sqlite3_stmt *st;

	if (index < 0) {
		return (int)index;
	}
	st = sl_slots[index].obj;
	out->columns = (uint32_t)sqlite3_column_count(st);
	out->parameters = (uint32_t)sqlite3_bind_parameter_count(st);
	out->busy = sqlite3_stmt_busy(st) != 0;
	out->readOnly = sqlite3_stmt_readonly(st) != 0;
	out->isExplain = sqlite3_stmt_isexplain(st);
	return 0;
}

SL_API int64_t
sl_statement_columns(int64_t stmt)
{
	sl_conn *c = NULL;
	int64_t index = findStatement(stmt, &c);

	return index < 0 ? index : (int64_t)sl_slots[index].ncols;
}

SL_API const char *
sl_statement_text(int64_t stmt, int what, int index, size_t *bytes)
{
	sl_conn *c = NULL;
	int64_t slot = findStatement(stmt, &c);
	sqlite3_stmt *st;
	const char *s = NULL;

	*bytes = 0;
	if (slot < 0) {
		return NULL;
	}
	st = sl_slots[slot].obj;
	switch (what) {
	case SL_STMT_SQL:
		s = sqlite3_sql(st);
		break;
	case SL_STMT_COLUMN_NAME:
		s = index >= 0 && index < sqlite3_column_count(st) ? sqlite3_column_name(st, index) : NULL;
		break;
	case SL_STMT_DECLTYPE:
		s = index >= 0 && index < sqlite3_column_count(st) ? sqlite3_column_decltype(st, index) : NULL;
		break;
	case SL_STMT_PARAMETER_NAME:
		s = index >= 1 && index <= sqlite3_bind_parameter_count(st) ? sqlite3_bind_parameter_name(st, index) : NULL;
		break;
	default:
		break;
	}
	if (s != NULL) {
		*bytes = strlen(s);
	}
	return s;
}

SL_API char *
sl_expanded_sql(int64_t stmt, size_t *bytes)
{
	sl_conn *c = NULL;
	int64_t slot = findStatement(stmt, &c);
	char *s;

	*bytes = 0;
	if (slot < 0) {
		return NULL;
	}
	s = sqlite3_expanded_sql(sl_slots[slot].obj);
	if (s != NULL) {
		*bytes = strlen(s);
	}
	return s;
}


/*** Bind (SPEC 3.12) ***/

SL_API int
sl_bind_start(int64_t stmt, int count)
{
	sl_conn *c = NULL;
	int64_t index;
	sqlite3_stmt *st;

	SL_ENTER();
	index = findStatement(stmt, &c);
	if (index >= 0 && (sl_slots[index].opLive || c->restricted != 0)) {
		index = SL_E_BUSY;       /* R-K6 */
	}
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	if (c->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	st = sl_slots[index].obj;
	if (count != sqlite3_bind_parameter_count(st)) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	sqlite3_reset(st);       /* binding a running statement is misuse */
	sqlite3_clear_bindings(st);
	nextExecution(&sl_slots[index]);
	SL_LEAVE();
	return 0;
}

/* buffer was allocated with sqlite3_malloc64: SQLite owns it from this call on */
static int
bindOwnedText(sqlite3_stmt *st, int index, uint8_t *buffer, size_t bytes)
{
	return sqlite3_bind_text64(st, index, (const char *)buffer, (sqlite3_uint64)bytes, sqlite3_free,
	                           SQLITE_UTF8);   /* R13: owned by SQLite */
}

static int
bindValue(sqlite3_stmt *st, int index, const sl_value *v, int kind, int *reason)
{
	switch (v->type) {
	case SL_NULL:
		return sqlite3_bind_null(st, index);
	case SL_INTEGER:
		return sqlite3_bind_int64(st, index, v->i);
	case SL_FLOAT:
		if (v->d != v->d) {           /* SQLite would store NULL */
			*reason = 3;
			return SL_BAD_VALUE;
		}
		return sqlite3_bind_double(st, index, v->d);
	case SL_TEXT:
		if (v->enc == SL_ENC_UTF8) {
			return sqlite3_bind_text64(st, index, v->p, (sqlite3_uint64)v->n, SQLITE_TRANSIENT, SQLITE_UTF8);
		}
		if (v->enc == SL_ENC_LATIN1) {
			const uint8_t *s = v->p;
			size_t bytes = sl_utf8_size_latin1(s, v->n);
			uint8_t *buffer;

			if (bytes == v->n) {      /* ASCII: SQLite's copy is the only one */
				return sqlite3_bind_text64(st, index, v->p, (sqlite3_uint64)v->n, SQLITE_TRANSIENT, SQLITE_UTF8);
			}
			buffer = sqlite3_malloc64(bytes);
			if (buffer == NULL) {
				return SQLITE_NOMEM;
			}
			sl_utf8_encode_latin1(s, v->n, buffer);
			return bindOwnedText(st, index, buffer, bytes);
		}
		if (v->enc == SL_ENC_UTF32) {
			size_t bad = 0;
			int64_t bytes = sl_utf8_size_wide(v->p, v->n, &bad);
			uint8_t *buffer;

			if (bytes < 0) {
				*reason = 4;
				return SL_BAD_VALUE;
			}
			buffer = sqlite3_malloc64(bytes == 0 ? 1 : (sqlite3_uint64)bytes);
			if (buffer == NULL) {
				return SQLITE_NOMEM;
			}
			sl_utf8_encode_wide(v->p, v->n, buffer);
			return bindOwnedText(st, index, buffer, (size_t)bytes);
		}
		return SL_E_OPTION;
	case SL_BLOB:
		if (kind == 1) {          /* a ByteArray bound as UTF-8 TEXT (SQLiteUtf8) */
			if (sl_utf8_validate(v->p, v->n) != v->n) {
				*reason = 5;
				return SL_BAD_UTF8;
			}
			return sqlite3_bind_text64(st, index, v->p, (sqlite3_uint64)v->n, SQLITE_TRANSIENT, SQLITE_UTF8);
		}
		return sqlite3_bind_blob64(st, index, v->n == 0 ? "" : v->p, (sqlite3_uint64)v->n, SQLITE_TRANSIENT);
	case SL_BAD:
		*reason = (int)v->i;
		return SL_BAD_VALUE;
	default:
		return SL_E_OPTION;
	}
}

SL_API int
sl_bind(int64_t stmt, int index, const sl_value *v, int kind, int *reason)
{
	sl_conn *c = NULL;
	int64_t slot;
	sqlite3_stmt *st;
	int rc;

	SL_ENTER();
	*reason = 0;
	slot = findStatement(stmt, &c);
	if (slot >= 0 && (sl_slots[slot].opLive || c->restricted != 0)) {
		slot = SL_E_BUSY;        /* R-K6 */
	}
	if (slot < 0) {
		SL_LEAVE();
		return (int)slot;
	}
	if (kind != 0 && kind != 1) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (kind == 1 && v->type != SL_BLOB) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	st = sl_slots[slot].obj;
	rc = bindValue(st, index, v, kind, reason);
	if (rc != SQLITE_OK) {
		/* nothing stays bound */
		sqlite3_reset(st);
		sqlite3_clear_bindings(st);
		nextExecution(&sl_slots[slot]);
	}
	SL_LEAVE();
	return rc;
}


/*** Reset ***/

SL_API int
sl_reset(int64_t stmt, int clear)
{
	sl_conn *c = NULL;
	int64_t index;
	int rc;

	SL_ENTER();
	index = findStatement(stmt, &c);
	if (index >= 0 && (sl_slots[index].opLive || c->restricted != 0)) {
		index = SL_E_BUSY;       /* R-K6 */
	}
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	if (c->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	rc = sqlite3_reset(sl_slots[index].obj);
	if (clear) {
		sqlite3_clear_bindings(sl_slots[index].obj);
	}
	nextExecution(&sl_slots[index]);
	SL_LEAVE();
	return rc;
}


/*** Fetch (SPEC 3.7, 3.10.6) ***/

/* 1 when the VM makes d an immediate SmallFloat64 (the glue's test) */
static int
smallFloat(double d)
{
	uint64_t bits;
	uint32_t exponent;

	memcpy(&bits, &d, sizeof bits);
	exponent = (uint32_t)(bits >> 52) & 0x7FF;
	return (exponent >= 897 && exponent <= 1151) || (bits << 1) == 0
	       || (exponent == 896 && (bits & ((UINT64_C(1) << 52) - 1)) != 0);
}

enum { ROW_OK = 0, ROW_NOMEM_IN_SQLITE = 1, ROW_BAD_UTF8 = 2, ROW_NO_BUFFER = 3, ROW_SINK_REFUSED = 4 };

/* Inlined where the compiler would not (two callers): the per-row code of
   the fetch stays one straight loop (gate G-C T6) */
#if defined(__GNUC__) || defined(__clang__)
# define SL_ALWAYS_INLINE static inline __attribute__((always_inline))
#else
# define SL_ALWAYS_INLINE static inline
#endif

/* reads the current row into rowValues; *bytes gets its estimate */
SL_ALWAYS_INLINE int
readRow(sqlite3 *db, sqlite3_stmt *st, uint32_t ncols, uint32_t textMode, uint32_t *flags, uint32_t *badColumn,
        uint64_t *bytes)
{
	uint32_t i;
	uint64_t estimate = 0;

	if (ncols > rowCapacity) {
		sl_value *grown = sqlite3_realloc64(rowValues, (sqlite3_uint64)ncols * sizeof *grown);

		if (grown == NULL) {
			return ROW_NO_BUFFER;
		}
		rowValues = grown;
		rowCapacity = ncols;
	}
	for (i = 0; i < ncols; i++) {
		sl_value *v = &rowValues[i];
		int col = (int)i;

		memset(v, 0, sizeof *v);
		v->type = sqlite3_column_type(st, col);
		estimate += 8;
		switch (v->type) {
		case SQLITE_INTEGER:
			v->type = SL_INTEGER;
			v->i = sqlite3_column_int64(st, col);
			if (v->i < SL_SMALLINT_MIN || v->i > SL_SMALLINT_MAX) {
				estimate += 16;
			}
			break;
		case SQLITE_FLOAT:
			v->type = SL_FLOAT;
			v->d = sqlite3_column_double(st, col);
			if (!smallFloat(v->d)) {
				estimate += 16;
			}
			break;
		case SQLITE_TEXT:
			v->type = SL_TEXT;
			v->p = sqlite3_column_text(st, col);
			v->n = (size_t)sqlite3_column_bytes(st, col);
			if (v->p == NULL) {             /* SQLite could not convert it (CS-M7) */
				return ROW_NOMEM_IN_SQLITE;
			}
			if (textMode == SL_TEXT_RAW) {
				v->textClass = -1;
				estimate += v->n;
			} else {
				sl_utf8_scan_t scan;

				v->textClass = sl_utf8_scan(v->p, v->n, &scan);
				v->chars = scan.chars;
				/* what the glue builds: a ByteString of chars bytes, or
				   4 bytes per code point of a WideString (U+FFFD for each
				   invalid byte), up to 4 times the UTF-8 bytes */
				estimate += v->textClass == SL_UTF8_WIDE || v->textClass == SL_UTF8_INVALID
				            ? (uint64_t)scan.chars * 4 : (uint64_t)scan.chars;
				if (v->textClass == SL_UTF8_INVALID) {
					if (textMode == SL_TEXT_STRICT) {
						*badColumn = i + 1;
						return ROW_BAD_UTF8;
					}
					*flags |= SL_FETCH_REPLACED;
					sl_stat[SL_STAT_UTF8_REPLACED] += scan.invalid;
				}
			}
			break;
		case SQLITE_BLOB:
			v->type = SL_BLOB;
			v->p = sqlite3_column_blob(st, col);
			v->n = (size_t)sqlite3_column_bytes(st, col);
			if (v->p == NULL && (v->n != 0 || sqlite3_errcode(db) == SQLITE_NOMEM)) {
				return ROW_NOMEM_IN_SQLITE;
			}
			if (v->p == NULL) {
				v->p = "";
			}
			estimate += v->n;
			break;
		default:
			v->type = SL_NULL;
			break;
		}
	}
	*bytes = estimate;
	return ROW_OK;
}

SL_API int
sl_value_of(sqlite3_value *v, sl_value *out)
{
	memset(out, 0, sizeof *out);
	out->type = SL_NULL;
	if (v == NULL) {
		return 0;
	}
	switch (sqlite3_value_type(v)) {
	case SQLITE_INTEGER:
		out->type = SL_INTEGER;
		out->i = sqlite3_value_int64(v);
		break;
	case SQLITE_FLOAT:
		out->type = SL_FLOAT;
		out->d = sqlite3_value_double(v);
		break;
	case SQLITE_TEXT: {
		sl_utf8_scan_t scan;

		out->type = SL_TEXT;
		out->p = sqlite3_value_text(v);
		out->n = (size_t)sqlite3_value_bytes(v);
		if (out->p == NULL) {
			return 1;
		}
		out->textClass = sl_utf8_scan(out->p, out->n, &scan);
		out->chars = scan.chars;
		if (out->textClass == SL_UTF8_INVALID) {
			sl_stat[SL_STAT_UTF8_REPLACED] += scan.invalid;
		}
		break;
	}
	case SQLITE_BLOB:
		out->type = SL_BLOB;
		out->p = sqlite3_value_blob(v);
		out->n = (size_t)sqlite3_value_bytes(v);
		if (out->p == NULL) {
			if (out->n != 0) {
				return 1;
			}
			out->p = "";
		}
		break;
	default:
		break;
	}
	return 0;
}

/* sqlite3_reset in a fetch: the aggregates' final callbacks it runs (a
   group still open) answer NULL without asking the image (slCallback.c,
   agy u6 A3) */
static void
fetchReset(sl_conn *c, sqlite3_stmt *st)
{
	c->resetting++;
	sqlite3_reset(st);
	c->resetting--;
}

/* A fetch that is a kit operation (op not NULL) marks its statement and its
   connection busy (R-K6) and makes op the connection's operation (the one
   slCallback.c's callbacks ask the image through) until it returns; its
   elapsed time leaves out the image's (DC-31) */
static void
opEnd(sl_conn *c, uint32_t index, struct cbk_op *op, struct cbk_op *outer)
{
	if (op != NULL) {
		c->op = outer;
		c->liveOps--;
		sl_live_ops--;
		sl_slots[index].opLive = 0;
	}
}

/* The fetch, inlined into its two entries so that the one without an
   operation (sl_fetch: every connection that does not call back, the eager
   path of T6) is compiled with op a constant NULL: its loop has neither the
   op's test per row nor the register the op holds (gate G-C T6: as
   sl_fetch's loop before the kit, but for the per-call checks) */

SL_ALWAYS_INLINE int
fetchWith(int64_t stmt, const sl_limits *lim, sl_row_sink sink, void *ctx, sl_fetch_result *out, struct cbk_op *op)
{
	sl_conn *c = NULL;
	int64_t index;
	sl_slot *s;
	sqlite3_stmt *st;
	sqlite3 *db;
	int64_t start;
	uint64_t byteCap, sliceUs, bytes = 0;
	uint32_t k = 0, flags = 0, badColumn = 0;
	int rc, result;
	struct cbk_op *outer;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	index = findStatement(stmt, &c);
	if (index >= 0 && (sl_slots[index].opLive || c->restricted != 0)) {
		index = SL_E_BUSY;       /* R-K6: an operation steps it already (SQLite: misuse) */
	}
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	if (lim->maxRows < 1 || lim->maxRows > SL_MAX_ROWS || lim->textMode > SL_TEXT_RAW || sink == NULL) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	s = &sl_slots[index];
	st = s->obj;
	db = c->db;
	sl_stat[SL_STAT_FETCHES]++;
	out->execution = s->execution;
	out->autocommitBefore = out->autocommitAfter = sqlite3_get_autocommit(db) != 0;
	if (c->backupDestinations != 0) {       /* CS-M1: nothing is called */
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	if (lim->execution != 0 && lim->execution != s->execution) {   /* CS-m5 */
		SL_LEAVE();
		return SL_STALE_CURSOR;
	}
	byteCap = lim->byteCap == 0 ? SL_DEFAULT_BYTE_CAP : lim->byteCap;
	sliceUs = lim->sliceMs == UINT32_MAX ? (uint64_t)SL_TIME_SLICE_MS * 1000 : (uint64_t)lim->sliceMs * 1000;
	start = sl_clock_us();
	sl_arm(c, stmt, lim->timeoutMs);
	outer = c->op;
	if (op != NULL) {
		c->op = op;
		c->textMode = lim->textMode;
		c->liveOps++;
		sl_live_ops++;
		s->opLive = 1;
		sl_cb_lifo(c, op);
	}
	rc = s->pending ? SQLITE_ROW : SQLITE_OK;
	for (;;) {
		uint64_t rowBytes = 0;
		int r;

		if (!s->pending) {
			rc = sqlite3_step(st);    /* may be long: only the progress handler cuts it */
			s = &sl_slots[index];
			if (rc == SQLITE_ROW) {
				s->pending = 1;
			}
		}
		if (rc != SQLITE_ROW) {
			break;
		}
		if (op != NULL && sl_cb_aborting(op)) {
			/* the image closes op (a collation that failed answers 0 and
			   SQLite went on to a row): no row reaches the sink, which
			   would allocate it into the batch, and the statement is reset
			   here, not left active for the image to reset (agy u6 A4) */
			fetchReset(c, st);
			nextExecution(s);
			flags |= SL_FETCH_RESET;
			result = SQLITE_ABORT;
			goto done;
		}
		{
			uint32_t n = (uint32_t)sqlite3_column_count(st);
			int reprepares = sqlite3_stmt_status(st, SQLITE_STMTSTATUS_REPREPARE, 0);

			if (n != s->ncols || reprepares != s->reprepares) {     /* CS-M2 */
				uint64_t h = columnsHash(st);
				int changed = n != s->ncols || h != s->columnsHash;

				s->ncols = n;
				s->reprepares = reprepares;
				s->columnsHash = h;
				if (changed) {
					result = SL_COLUMNS_CHANGED;
					flags |= SL_FETCH_PENDING;
					goto done;
				}
			}
		}
		r = readRow(db, st, s->ncols, lim->textMode, &flags, &badColumn, &rowBytes);
		if (r == ROW_OK) {
			r = sink(ctx, rowValues, s->ncols);
			r = r == 0 ? ROW_OK : r == SL_SINK_NO_BUFFER ? ROW_NO_BUFFER : ROW_SINK_REFUSED;
			s = &sl_slots[index];
		}
		if (r == ROW_NOMEM_IN_SQLITE || r == ROW_NO_BUFFER) {
			/* CS-M7: the row is not delivered.  ROW_NO_BUFFER: SQLite's
			   heap (under the hard limit) refused a buffer of the plugin's
			   own, the engine's row or the glue's, which a GC of object
			   memory cannot help (SPEC 3.9) */
#ifdef SL_TESTING
			if (r == ROW_NOMEM_IN_SQLITE) {
				nullConversions++;
			}
#endif
			fetchReset(c, st);
			nextExecution(s);
			flags |= SL_FETCH_RESET;
			result = SQLITE_NOMEM;
			goto done;
		}
		if (r == ROW_BAD_UTF8) {                /* strict mode; not resumable (CS-m17) */
			fetchReset(c, st);
			nextExecution(s);
			flags |= SL_FETCH_RESET;
			out->utf8Column = badColumn;
			result = SL_BAD_UTF8;
			goto done;
		}
		if (r != ROW_OK) {                      /* ROW_SINK_REFUSED: object memory */
			flags |= SL_FETCH_ALLOCATION | SL_FETCH_PENDING;
			if (k > 0) {
				sl_stat[SL_STAT_NEED_GC]++;
				result = SL_NEED_GC;
				goto done;
			}
			/* nothing delivered: a failure the VM retries (R12); its time is carried */
			sl_stat[SL_STAT_NO_MEMORY]++;
			s->carriedUs += (uint64_t)(sl_clock_us() - start - c->imageUs);
			opEnd(c, (uint32_t)index, op, outer);
			sl_disarm(c);
			SL_LEAVE();
			return SL_E_NOMEM;
		}
		s = &sl_slots[index];
		s->pending = 0;
		k++;
		s->rowsThisExecution++;
		bytes += rowBytes;
		if (k >= lim->maxRows) {
			flags |= SL_FETCH_MAX_ROWS;
			result = SQLITE_ROW;
			goto done;
		}
		if (bytes >= byteCap) {
			flags |= SL_FETCH_BYTE_CAP;
			result = SQLITE_ROW;
			goto done;
		}
		if (sliceUs != 0 && (uint64_t)(sl_clock_us() - start) >= sliceUs) {     /* between rows */
			flags |= SL_FETCH_SLICE;
			sl_stat[SL_STAT_SLICES]++;
			result = SQLITE_ROW;
			goto done;
		}
	}
	s = &sl_slots[index];
	if (rc == SQLITE_DONE) {
		fetchReset(c, st);
		nextExecution(s);
		flags |= SL_FETCH_RESET;
		result = SQLITE_DONE;
	} else if ((rc & 0xFF) == SQLITE_INTERRUPT && c->deadlineFired) {
		fetchReset(c, st);
		nextExecution(s);
		flags |= SL_FETCH_RESET | SL_FETCH_DEADLINE;
		sl_stat[SL_STAT_TIMEOUTS]++;
		result = SL_TIMEOUT;
	} else if ((rc & 0xFF) == SQLITE_BUSY || (rc & 0xFF) == SQLITE_LOCKED) {
		/* not reset: stepping again retries; never retry after rows of this execution (CS-M8) */
		if (s->rowsThisExecution > 0) {
			flags |= SL_FETCH_BUSY_AFTER_ROWS;
		}
		sl_stat[SL_STAT_BUSY]++;
		result = rc;
	} else {
		fetchReset(c, st);     /* the code is the step's; rows delivered stay valid */
		nextExecution(s);
		flags |= SL_FETCH_RESET;
		result = rc;
	}
done:
	s = &sl_slots[index];
	out->rows = k;
	out->flags = flags;
	out->bytes = bytes;
	out->callbacks = c->callbacks;
	/* the time spent in SQLite: the image's time is not counted (DC-31), as
	   the deadline does not count it, when it was measured: in a timed call
	   (a deadline or a progress block); else the wall time, the blocks
	   included (agy u6 A15: documented, two clock reads per callback
	   saved) */
	out->elapsedUs = (uint64_t)(sl_clock_us() - start - c->imageUs) + s->carriedUs;
	s->carriedUs = 0;
	out->autocommitAfter = sqlite3_get_autocommit(db) != 0;
	out->execution = s->execution;
	sl_stat[SL_STAT_ROWS] += k;
	opEnd(c, (uint32_t)index, op, outer);
	sl_disarm(c);
	SL_LEAVE();
	return result;
}

SL_API int
sl_fetch(int64_t stmt, const sl_limits *lim, sl_row_sink sink, void *ctx, sl_fetch_result *out)
{
	return fetchWith(stmt, lim, sink, ctx, out, NULL);
}

SL_API int
sl_fetch_op(int64_t stmt, const sl_limits *lim, sl_row_sink sink, void *ctx, sl_fetch_result *out,
            struct cbk_op *op)
{
	return fetchWith(stmt, lim, sink, ctx, out, op);
}
