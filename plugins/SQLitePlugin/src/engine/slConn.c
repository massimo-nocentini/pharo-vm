/* slConn.c -- connections of the SQLitePlugin's engine (SPEC 3.3, 3.5, 3.6,
 * 3.8, 3.10.3): open with the URI checks, the hardening and the clamps; the
 * limit and db-config tables; the busy and progress handlers; the close
 * cascade; release and release-all.
 *
 * Open (SPEC 3.6): sqlite3_open_v2 with the mapped flags and
 * SQLITE_OPEN_EXRESCODE; a failed open closes the handle SQLite gives back
 * and answers the code (no slot).  Then the VFS of "main" is read with
 * SQLITE_FCNTL_VFSNAME and must be one of the list below, and a URI must not
 * set nolock (CS-M12: unix-none and nolock=1 drop the locks between two
 * connections of one process).  Then, always: DEFENSIVE on, TRUSTED_SCHEMA
 * off, ATTACH_CREATE and ATTACH_WRITE off (through the typed wrapper of
 * slEngine.c, rule R10), every limit at its value at open (the platform caps
 * of SPEC 2.5; ATTACHED 0, so ATTACH and VACUUM INTO fail until the image
 * raises it, section 10 Q2), the busy handler (answers 0 at once: a sleep in
 * the VM thread could only expire), the progress handler every 1000 VM
 * opcodes, the authorizer of slFunc.c and its linear-time instr and replace
 * (a failed registration answers SQLITE_NOMEM).
 *
 * ATTACH (section 10, Q2; docs-api-6): the db-config option ALLOW_ATTACH,
 * which the image's allowAttach: sets, is the only switch.  Its value, the
 * grant (0 at open, at most 10), also sets the ATTACHED limit to it and both
 * ATTACH switches to grant > 0.  The ATTACHED limit can be lowered and
 * raised again, but never above the grant: a limit alone (limitAt:put:,
 * limits:) cannot turn ATTACH on.  SQLite's own SQLITE_LIMIT_ATTACHED is
 * kept at max(1, value), because plain VACUUM attaches a temporary database
 * ('') and fails under a limit of 0.  While the grant or the value is 0 the
 * authorizer refuses every ATTACH but that of '' (VACUUM's own, or a
 * temporary database), so ATTACH of a file and VACUUM INTO answer 23
 * SQLITE_AUTH.  The handlers get the connection's
 * sl_conn block, which never moves (CS-M3).  No signal handler (section 10,
 * Q5): a running step stops only at a deadline the image armed.
 *
 * Close (SPEC 3.5): every session, then every backup whose destination or
 * source is the connection, every blob, every statement, then sqlite3_close.
 * Test builds check first that no child is left (sqlite3_close answers 0
 * with a live destination backup or session, CS-m3).  If sqlite3_close
 * refuses (a child the table does not know: a plugin bug), the engine falls
 * back to sqlite3_close_v2 once, counted as a plugin bug.
 *
 * The limit indices map to SQLite's by name (SPEC 3.10.3, 3.10.4), with the
 * cap each value is clamped to and the value set at every open (SPEC 2.5;
 * section 10: LIKE_PATTERN_LENGTH 200 natively, 100 on Emscripten; ATTACHED
 * 0 at open, cap 10; COLUMN 600 / 300 and TRIGGER_DEPTH 400 / 200, which
 * bound C recursions, slPrivate.h).  The caps not lowered by the plugin are
 * SQLite's compile-time maxima.  COMPOUND_SELECT 0 is set as 1: SQLite reads
 * 0 there, and only there, as "no limit".
 */

#include <string.h>

#include "slPrivate.h"

SL_API const sl_limit_row sl_limit_table[SL_LIMIT_COUNT] = {
	/* SL_LIMIT_LENGTH */              { SQLITE_LIMIT_LENGTH, SL_CAP_LENGTH, SL_CAP_LENGTH },
	/* SL_LIMIT_SQL_LENGTH */          { SQLITE_LIMIT_SQL_LENGTH, SL_CAP_SQL_LENGTH, SL_CAP_SQL_LENGTH },
	/* SL_LIMIT_COLUMN */              { SQLITE_LIMIT_COLUMN, SL_CAP_COLUMN, SL_CAP_COLUMN },
	/* SL_LIMIT_EXPR_DEPTH */          { SQLITE_LIMIT_EXPR_DEPTH, SL_CAP_EXPR_DEPTH, SL_CAP_EXPR_DEPTH },
	/* SL_LIMIT_COMPOUND_SELECT */     { SQLITE_LIMIT_COMPOUND_SELECT, 500, 500 },
	/* SL_LIMIT_VDBE_OP */             { SQLITE_LIMIT_VDBE_OP, 250000000, 250000000 },
	/* SL_LIMIT_FUNCTION_ARG */        { SQLITE_LIMIT_FUNCTION_ARG, 1000, 1000 },
	/* SL_LIMIT_ATTACHED */            { SQLITE_LIMIT_ATTACHED, 10, 0 },
	/* SL_LIMIT_LIKE_PATTERN_LENGTH */ { SQLITE_LIMIT_LIKE_PATTERN_LENGTH, SL_CAP_LIKE_PATTERN, SL_CAP_LIKE_PATTERN },
	/* SL_LIMIT_VARIABLE_NUMBER */     { SQLITE_LIMIT_VARIABLE_NUMBER, 32766, 32766 },
	/* SL_LIMIT_TRIGGER_DEPTH */       { SQLITE_LIMIT_TRIGGER_DEPTH, SL_CAP_TRIGGER_DEPTH, SL_CAP_TRIGGER_DEPTH },
	/* SL_LIMIT_SCHEMA */              { SQLITE_LIMIT_SCHEMA, 10000000, 10000000 },
	/* SL_LIMIT_TRIGGER_STEPS */       { SQLITE_LIMIT_TRIGGER_STEPS, 65000, 65000 },
	/* SL_LIMIT_PARSER_DEPTH */        { SQLITE_LIMIT_PARSER_DEPTH, 2500, 2500 }
};

/* the db-config indices of slEngine.h; FP_DIGITS is the only non-switch of
   SQLite's, ALLOW_ATTACH the plugin's own (no SQLite id) */
static const int configIds[SL_CONFIG_COUNT] = {
	SQLITE_DBCONFIG_ENABLE_FKEY, SQLITE_DBCONFIG_ENABLE_TRIGGER, SQLITE_DBCONFIG_ENABLE_VIEW,
	SQLITE_DBCONFIG_DEFENSIVE, SQLITE_DBCONFIG_TRUSTED_SCHEMA, SQLITE_DBCONFIG_ENABLE_ATTACH_CREATE,
	SQLITE_DBCONFIG_ENABLE_ATTACH_WRITE, SQLITE_DBCONFIG_FP_DIGITS, SQLITE_DBCONFIG_ENABLE_COMMENTS, 0
};

/* The VFS a connection may use (SPEC 3.6, DEFAULT-8): the default, the
   dot-file and exclusive locking styles and memdb; on Windows the default,
   win32-longpath and memdb.  Never unix-none. */
static const char *const allowedVfs[] = {
#ifdef _WIN32
	"win32", "win32-longpath", "memdb",
#else
	"unix", "unix-dotfile", "unix-excl", "memdb",
#endif
	NULL
};

SL_API int
sl_vfs_allowed(const char *name, size_t length)
{
	int i;

	for (i = 0; allowedVfs[i] != NULL; i++) {
		if (strlen(allowedVfs[i]) == length && memcmp(allowedVfs[i], name, length) == 0) {
			return 1;
		}
	}
	return 0;
}


/*** Lookups ***/

SL_API uint32_t sl_live_ops;

/* The connection of a live handle; NULL with *err SL_E_* (SL_E_BUSY while
   the image runs its authorizer or progress block: SQLite's rule is that
   they do not use their connection) */
SL_API sl_conn *
sl_conn_find(int64_t db, int *err)
{
	int64_t index = sl_slot_find(db, SL_KIND_CONNECTION);
	sl_conn *c;

	if (index < 0) {
		*err = (int)index;
		return NULL;
	}
	c = sl_slots[index].obj;
	if (c->restricted != 0) {
		*err = SL_E_BUSY;
		return NULL;
	}
	return c;
}

SL_API int
sl_conn_restricted(const sl_conn *c)
{
	return c->restricted != 0 ? SL_E_BUSY : 0;
}

SL_API sl_conn *
sl_conn_of(uint32_t index)
{
	return sl_slots[sl_slots[index].parentA - 1].obj;
}

SL_API int
sl_check(int64_t h, int kind)
{
	int64_t index = sl_slot_find(h, kind);

	return index < 0 ? (int)index : 0;
}


/*** Handlers (SPEC 3.8) ***/

SL_API int
sl_busy(void *conn, int count)
{
	(void)conn;
	(void)count;
	return 0;        /* SQLITE_BUSY reaches the image at once */
}

/* Every 1000 VM opcodes: stops the statement (1) at the armed deadline, for
   an operation whose collation could not answer (slCallback.c: the
   comparisons answer 0 until here), or when the image's progress block,
   run once its period of SQLite time is over, answers false */
SL_API int
sl_progress(void *conn)
{
	sl_conn *c = conn;
	int64_t now;

	c->callbacks++;
	if (c->abortRequested) {
		c->zeroCompares = 0;
		return 1;
	}
	if (c->deadlineUs == 0 && c->progressDueUs == 0) {
		return 0;
	}
	now = sl_clock_us();
	if (c->deadlineUs != 0 && now >= c->deadlineUs) {
		c->deadlineFired = 1;
		return 1;
	}
	if (c->progressDueUs != 0 && now >= c->progressDueUs) {
		return sl_cb_progress(c, now);
	}
	return 0;
}

/* The state of one engine call that runs SQL (prepare, fetch, apply): its
   deadline (timeoutMs from now, 0 none), the progress block's first time
   when the image set one; the callback fields start over */
SL_API void
sl_arm(sl_conn *c, int64_t stmt, uint32_t timeoutMs)
{
	int64_t now = timeoutMs != 0 || c->progressTag != 0 ? sl_clock_us() : 0;

	c->deadlineUs = timeoutMs != 0 ? now + (int64_t)timeoutMs * 1000 : 0;
	c->deadlineFired = 0;
	c->callbacks = 0;
	c->current = stmt;
	c->imageUs = 0;
	c->armedUs = now;
	c->progressDueUs = c->progressTag != 0 ? now + c->progressPeriodUs : 0;
	c->abortRequested = 0;
	c->userInterrupted = 0;
	c->zeroCompares = 0;
	c->interruptSent = 0;
}

SL_API void
sl_disarm(sl_conn *c)
{
	c->deadlineUs = 0;
	c->deadlineFired = 0;
	c->current = 0;
	c->progressDueUs = 0;
	c->abortRequested = 0;
	c->userInterrupted = 0;
	/* out of any transaction: nothing is left that a failed collation could
	   have written (slCallback.c's commit hook) */
	if (c->poisoned && sqlite3_get_autocommit(c->db)) {
		c->poisoned = 0;
	}
}


/*** Release and the close cascade (SPEC 3.5) ***/

static void closeConnection(uint32_t index);

/* releases the object of a live slot, then the slot */
SL_API void
sl_release_index(uint32_t index)
{
	sl_slot *s = &sl_slots[index];
	void *obj = s->obj;

	switch (s->kind) {
	case SL_KIND_CONNECTION:
		closeConnection(index);
		return;
	case SL_KIND_STATEMENT:
		sqlite3_finalize(obj);
		break;
	case SL_KIND_BLOB:
		sqlite3_blob_close(obj);
		break;
	case SL_KIND_BACKUP:
		sqlite3_backup_finish(obj);  /* NULL (a no-op) once a step finished it */
		break;
	case SL_KIND_SESSION:
		sqlite3session_delete(obj);
		break;
	default:
		sl_stat[SL_STAT_BUGS]++;
		break;
	}
	sl_slot_free(index);
}

static void
closeConnection(uint32_t index)
{
	static const int order[4] = { SL_KIND_SESSION, SL_KIND_BACKUP, SL_KIND_BLOB, SL_KIND_STATEMENT };
	sl_conn *c = sl_slots[index].obj;
	sqlite3 *db = c->db;
	int k, rc;

	for (k = 0; k < 4; k++) {
		uint32_t child = sl_child_first(index), next;

		while (child != 0) {
			next = sl_child_next(index, child);
			if (sl_slots[child - 1].kind == order[k]) {
				sl_release_index(child - 1);
				sl_stat[SL_STAT_CASCADE]++;
			}
			child = next;
		}
	}
#ifdef SL_TESTING
	/* sqlite3_close answers 0 with a live destination backup or session
	   (CS-m3): the table itself must show no child left */
	for (k = 1; k < SL_KINDS; k++) {
		if (c->live[k] != 0) {
			sl_stat[SL_STAT_BUGS]++;
		}
	}
	if (sl_slots[index].firstChild != 0 || c->backupDestinations != 0) {
		sl_stat[SL_STAT_BUGS]++;
	}
#endif
	rc = sqlite3_close(db);
	if (rc != SQLITE_OK) {
		/* a statement or a source backup the table does not know: a plugin bug */
		sqlite3_close_v2(db);   /* R4: the one close_v2 fallback (SPEC 3.5) */
		sl_stat[SL_STAT_CLOSE_FALLBACKS]++;
		sl_stat[SL_STAT_BUGS]++;
	}
	sqlite3_free(c);
	sl_slot_free(index);
}

SL_API int
sl_release(int64_t h)
{
	int64_t index;

	SL_ENTER();
	index = sl_slot_find_any(h);
	if (index < 0) {
		SL_LEAVE();
		return 0;
	}
	{
		/* R-K6: a statement a kit operation steps, a connection with a live
		   operation (its cascade would finalize the statement under it), or
		   one whose authorizer or progress block runs */
		sl_slot *s = &sl_slots[index];
		sl_conn *c = s->kind == SL_KIND_CONNECTION ? s->obj : sl_conn_of((uint32_t)index);
		/* a backup's source (parent B) too: its finish reads it */
		const sl_conn *b = s->kind == SL_KIND_BACKUP && s->parentB != 0 && s->obj != NULL
		                   ? sl_slots[s->parentB - 1].obj : NULL;

		if (c->restricted != 0 || (b != NULL && b->restricted != 0)
		    || (s->kind == SL_KIND_CONNECTION && c->liveOps != 0) || s->opLive) {
			SL_LEAVE();
			return SL_E_BUSY;
		}
	}
	sl_release_index((uint32_t)index);
	SL_LEAVE();
	return 1;
}

SL_API int
sl_release_all(void)
{
	uint32_t i;
	int closed = 0;

	if (sl_live_ops != 0) {
		return SL_E_BUSY;        /* R-K6: an operation's stack runs SQLite on one of them */
	}
	SL_ENTER();
	for (i = 0; i < sl_slot_count; i++) {
		if (sl_slots[i].live && sl_slots[i].kind == SL_KIND_CONNECTION) {
			closeConnection(i);
			closed++;
		}
	}
	for (i = 0; i < sl_slot_count; i++) {          /* nothing can be left: every child has a connection */
		if (sl_slots[i].live) {
			sl_stat[SL_STAT_BUGS]++;
			sl_release_index(i);
		}
	}
	sl_table_new_nonce();
	SL_LEAVE();
	return closed;
}


/*** Open (SPEC 3.6) ***/

/* 1 when the main database of db uses a VFS outside the list, or a URI set
   nolock: such a connection is refused (CS-M12) */
static int
refusedAfterOpen(sqlite3 *db, int uri)
{
	char *name = NULL;
	int refused = 0;

	if (sqlite3_file_control(db, "main", SQLITE_FCNTL_VFSNAME, &name) == SQLITE_OK && name != NULL) {
		/* memdb answers "memdb(<address>,<size>)" */
		refused = !sl_vfs_allowed(name, strcspn(name, "("));
	}
	sqlite3_free(name);
	if (!refused && uri) {
		const char *file = sqlite3_db_filename(db, "main");

		refused = file != NULL && sqlite3_uri_boolean(file, "nolock", 0);
	}
	return refused;
}

SL_API int64_t
sl_open(const char *pathUtf8, uint32_t flags, const char *vfs)
{
	sqlite3 *db = NULL;
	sl_conn *c;
	int rc, i, sqlFlags;
	int64_t h;

	SL_ENTER();
	if ((flags & ~(uint32_t)SL_OPEN_ALL) != 0
	    || (flags & (SL_OPEN_READONLY | SL_OPEN_CREATE)) == (SL_OPEN_READONLY | SL_OPEN_CREATE)
	    || pathUtf8 == NULL || (vfs != NULL && !sl_vfs_allowed(vfs, strlen(vfs)))) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if ((rc = sl_table_reserve()) != 0) {
		SL_LEAVE();
		return rc;
	}
	c = sqlite3_malloc64(sizeof *c);
	if (c == NULL) {
		sl_stat[SL_STAT_OPEN_FAILURES]++;
		SL_LEAVE();
		return SQLITE_NOMEM;
	}
	memset(c, 0, sizeof *c);
	sqlFlags = SQLITE_OPEN_EXRESCODE
	           | ((flags & SL_OPEN_READONLY) != 0 ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE)
	           | ((flags & SL_OPEN_CREATE) != 0 ? SQLITE_OPEN_CREATE : 0)
	           | ((flags & SL_OPEN_URI) != 0 ? SQLITE_OPEN_URI : 0)
	           | ((flags & SL_OPEN_MEMORY) != 0 ? SQLITE_OPEN_MEMORY : 0)
	           | ((flags & SL_OPEN_NOFOLLOW) != 0 ? SQLITE_OPEN_NOFOLLOW : 0);
	rc = sqlite3_open_v2(pathUtf8, &db, sqlFlags, vfs);
	if (rc != SQLITE_OK) {
		sqlite3_close(db);            /* SQLite gives a handle back even then (NULL only without memory) */
		sqlite3_free(c);
		sl_stat[SL_STAT_OPEN_FAILURES]++;
		SL_LEAVE();
		return rc;
	}
	if (refusedAfterOpen(db, (flags & SL_OPEN_URI) != 0)) {
		sqlite3_close(db);
		sqlite3_free(c);
		sl_stat[SL_STAT_OPEN_FAILURES]++;
		SL_LEAVE();
		return SL_BAD_VALUE;
	}
	if (sl_register_functions(db) != SQLITE_OK) {
		sqlite3_close(db);
		sqlite3_free(c);
		sl_stat[SL_STAT_OPEN_FAILURES]++;
		SL_LEAVE();
		return SQLITE_NOMEM;
	}
	sl_db_config_int(db, SQLITE_DBCONFIG_DEFENSIVE, 1, NULL);
	sl_db_config_int(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, NULL);
	sl_db_config_int(db, SQLITE_DBCONFIG_ENABLE_ATTACH_CREATE, 0, NULL);
	sl_db_config_int(db, SQLITE_DBCONFIG_ENABLE_ATTACH_WRITE, 0, NULL);
	for (i = 0; i < SL_LIMIT_COUNT; i++) {
		sqlite3_limit(db, sl_limit_table[i].sqliteId, (int)sl_limit_table[i].atOpen);
	}
	/* the ATTACHED gate is the authorizer's (see the header): SQLite's own
	   limit stays >= 1, or plain VACUUM, which attaches a temporary
	   database, fails with "too many attached databases - max 0" */
	c->attached = sl_limit_table[SL_LIMIT_ATTACHED].atOpen;
	c->attachGrant = 0;
	sqlite3_limit(db, SQLITE_LIMIT_ATTACHED, 1);
	c->db = db;
	c->uri = (flags & SL_OPEN_URI) != 0;
	sqlite3_busy_handler(db, sl_busy, c);
	sqlite3_progress_handler(db, SL_PROGRESS_PERIOD, sl_progress, c);
	sqlite3_set_authorizer(db, sl_authorize, c);
	h = sl_slot_new(SL_KIND_CONNECTION, c, 0, 0);
	sl_stat[SL_STAT_OPENS]++;
	SL_LEAVE();
	return h;
}


/*** Connection state (SPEC 3.10.3) ***/

SL_API int
sl_last_error(int64_t db, sl_error_t *out)
{
	int err = 0;
	sl_conn *c = sl_conn_find(db, &err);

	if (c == NULL) {
		return err;
	}
	out->code = sqlite3_errcode(c->db);
	out->extendedCode = sqlite3_extended_errcode(c->db);
	out->message = sqlite3_errmsg(c->db);
	if (out->message == NULL) {
		out->message = "";
	}
	out->messageBytes = strlen(out->message);
	out->offset = sqlite3_error_offset(c->db);
	return 0;
}

SL_API const char *
sl_errstr(int64_t code)
{
	if (code < INT32_MIN || code > INT32_MAX) {
		return NULL;
	}
	return sqlite3_errstr((int)code);
}

SL_API int
sl_connection_info(int64_t db, sl_conn_info_t *out)
{
	int err = 0, cur = 0, high = 0, k;
	sl_conn *c = sl_conn_find(db, &err);

	if (c == NULL) {
		return err;
	}
	out->changes = sqlite3_changes64(c->db);
	out->totalChanges = sqlite3_total_changes64(c->db);
	out->lastInsertRowid = sqlite3_last_insert_rowid(c->db);
	out->autocommit = sqlite3_get_autocommit(c->db) != 0;
	out->txnState = sqlite3_txn_state(c->db, NULL);
	out->readOnly = sqlite3_db_readonly(c->db, "main");
	out->filename = sqlite3_db_filename(c->db, "main");
	if (out->filename == NULL) {
		out->filename = "";
	}
	sqlite3_db_status(c->db, SQLITE_DBSTATUS_CACHE_USED, &cur, &high, 0);
	out->cacheUsed = cur;
	for (k = 0; k < SL_KINDS; k++) {
		out->live[k] = c->live[k];
	}
	out->live[SL_KIND_CONNECTION] = 0;
	return 0;
}

/* attach-limit0-prepared-stmt: the authorizer runs at prepare time only, and
   SQLite's own ATTACHED limit stays at max(1, value), so an ATTACH prepared
   while files could be attached would still run once they no longer can.
   When the plugin's switch goes from open (grant and ATTACHED above 0) to
   shut, the authorizer is set again, which expires every statement of the
   connection (advisory: a running one runs to its end; the others are
   prepared again at their next step, and an ATTACH is then refused).
   Taking the grant back changes the ATTACH switches in db->flags, which
   expires them too, but not when the switches were already off. */
static void
sl_attach_shut(sl_conn *c, int wasOpen)
{
	if (wasOpen && (c->attachGrant == 0 || c->attached == 0)) {
		sqlite3_set_authorizer(c->db, sl_authorize, c);
	}
}

SL_API int64_t
sl_set_limit(int64_t db, int index, int64_t value)
{
	int err = 0, previous;
	sl_conn *c = sl_conn_find(db, &err);

	if (c == NULL) {
		return err;
	}
	if (index < 0 || index >= SL_LIMIT_COUNT) {
		return SL_E_OPTION;
	}
	previous = index == SL_LIMIT_ATTACHED ? (int)c->attached : sqlite3_limit(c->db, sl_limit_table[index].sqliteId, -1);
	if (value >= 0) {
		/* clamped in 64 bits before the cast (CS-m13): 2^32 + 5 must not become 5 */
		int64_t v = value > sl_limit_table[index].cap ? sl_limit_table[index].cap : value;

		if (index == SL_LIMIT_ATTACHED) {
			int wasOpen = c->attachGrant > 0 && c->attached > 0;

			v = v > c->attachGrant ? c->attachGrant : v;     /* never above allowAttach:'s grant */
			c->attached = v;
			sl_attach_shut(c, wasOpen);
			v = v < 1 ? 1 : v;
		} else if (index == SL_LIMIT_COMPOUND_SELECT && v == 0) {
			v = 1;         /* SQLite reads 0 as "no limit" here (and only here) */
		}
		sqlite3_limit(c->db, sl_limit_table[index].sqliteId, (int)v);
	}
	return previous;
}

SL_API int64_t
sl_db_config(int64_t db, int option, int64_t value)
{
	int err = 0, in, out = 0;
	sl_conn *c = sl_conn_find(db, &err);

	if (c == NULL) {
		return err;
	}
	if (option < 0 || option >= SL_CONFIG_COUNT) {
		return SL_E_OPTION;
	}
	if (option == SL_CONFIG_ALLOW_ATTACH) {
		/* the grant: the only way to ATTACH files; it sets the limit and both switches */
		if (value > sl_limit_table[SL_LIMIT_ATTACHED].cap) {
			return SL_E_OPTION;
		}
		if (value >= 0) {
			int on = value > 0, wasOpen = c->attachGrant > 0 && c->attached > 0;

			if (sl_db_config_int(c->db, SQLITE_DBCONFIG_ENABLE_ATTACH_CREATE, on, NULL) != SQLITE_OK
			    || sl_db_config_int(c->db, SQLITE_DBCONFIG_ENABLE_ATTACH_WRITE, on, NULL) != SQLITE_OK) {
				return SL_E_OPTION;
			}
			c->attachGrant = value;
			c->attached = value;
			sl_attach_shut(c, wasOpen);
			sqlite3_limit(c->db, SQLITE_LIMIT_ATTACHED, value < 1 ? 1 : (int)value);
		}
		return c->attachGrant;
	}
	if (option == SL_CONFIG_FP_DIGITS) {
		/* SQLite takes 4..23 (it ignores 3 silently, CS-m10); 0 only queries */
		if (value >= 0 && (value < 4 || value > 23)) {
			return SL_E_OPTION;
		}
		in = value < 0 ? 0 : (int)value;
	} else {
		if (value > 1) {
			return SL_E_OPTION;
		}
		in = value < 0 ? -1 : (int)value;
	}
	if (sl_db_config_int(c->db, configIds[option], in, &out) != SQLITE_OK) {
		return SL_E_OPTION;
	}
	return out;
}


#ifdef SL_TESTING
SL_API void *
sl_test_raw(int64_t h)
{
	int64_t index = sl_slot_find_any(h);

	if (index < 0) {
		return NULL;
	}
	return sl_slots[index].kind == SL_KIND_CONNECTION ? ((sl_conn *)sl_slots[index].obj)->db : sl_slots[index].obj;
}

SL_API int64_t
sl_test_adopt(int kind, void *object, int64_t parentA, int64_t parentB)
{
	int64_t a, b = -1;
	int rc;

	if (kind <= SL_KIND_CONNECTION || kind >= SL_KINDS) {
		return SL_E_OPTION;
	}
	a = sl_slot_find(parentA, SL_KIND_CONNECTION);
	if (a < 0) {
		return a;
	}
	if (parentB != 0) {
		b = sl_slot_find(parentB, SL_KIND_CONNECTION);
		if (b < 0) {
			return b;
		}
	}
	if ((rc = sl_table_reserve()) != 0) {
		return rc;
	}
	return sl_slot_new(kind, object, (uint32_t)a + 1, (uint32_t)(b + 1));
}
#endif
