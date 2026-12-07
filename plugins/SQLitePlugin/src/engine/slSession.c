/* slSession.c -- sessions and changesets of the SQLitePlugin's engine
 * (SPEC 3.10.8, 3.12): sessions (a handle each, a child of their
 * connection: they must be deleted before it closes, sqlite3.h 11663),
 * invert, combine (a changegroup inside one call), decode (an iterator
 * inside one call) and apply with the conflict policy and its log.
 * Changeset iterators and changegroups never outlive a call, so they get no
 * handle; no image code runs inside SQLite's callbacks (the glue's sinks
 * only build objects).
 *
 * A session is created with SQLITE_SESSION_OBJCONFIG_SIZE on (through the
 * typed wrapper of slEngine.c, rule R10), so that changeset_size works.
 * The calls that read the database through a session (attach, changeset)
 * and apply are refused on the destination of a live backup (CS-M1), as
 * create is.
 *
 * Apply: the policy table answers SQLite's conflict handler (OMIT, REPLACE
 * only for DATA and CONFLICT, ABORT: SQLite treats REPLACE elsewhere as
 * misuse, so it is refused before anything runs), the names filter
 * answers xFilter, each conflict is counted and logged while the log has
 * room (a failed allocation only stops the logging).  The connection's
 * deadline bounds it through the progress handler: a cut apply answers
 * SL_TIMEOUT and leaves nothing (K G3: 200,000 inserts cut after 200
 * callbacks, 0 rows, autocommit 1).  Changesets from untrusted sources
 * are an attack surface (CVE-2026-119379, fixed in 3.54.0): the lane
 * sessionfuzz runs SQLite's own corpus.
 */

#include <limits.h>
#include <string.h>

#include "slPrivate.h"

/* the savepoint of the plugin around an apply (sl_changeset_apply) */
#define SL_APPLY_SAVEPOINT "pharo_sqlite_plugin_apply"

/*** Sessions ***/

SL_API int64_t
sl_session_create(int64_t db, const char *schema)
{
	int err = 0, rc, on = 1;
	sl_conn *c = sl_conn_find(db, &err);
	sqlite3_session *s = NULL;
	int64_t h;

	SL_ENTER();
	if (c == NULL) {
		SL_LEAVE();
		return err;
	}
	if (schema == NULL) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (c->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	if ((rc = sl_table_reserve()) != 0) {
		SL_LEAVE();
		return rc;
	}
	rc = sqlite3session_create(c->db, schema, &s);
	if (rc != SQLITE_OK) {
		SL_LEAVE();
		return rc;
	}
	rc = sl_session_config_int(s, SQLITE_SESSION_OBJCONFIG_SIZE, &on);
	if (rc != SQLITE_OK) {
		sqlite3session_delete(s);
		SL_LEAVE();
		return rc;
	}
	h = sl_slot_new(SL_KIND_SESSION, s, c->index + 1, 0);
	SL_LEAVE();
	return h;
}

/* the session of a live handle, or NULL with *err (SL_E_* or SL_BACKUP_DESTINATION when
   the call reads the database) */
static sqlite3_session *
sessionOf(int64_t session, int readsDatabase, int *err)
{
	int64_t index = sl_slot_find(session, SL_KIND_SESSION);

	if (index < 0) {
		*err = (int)index;
		return NULL;
	}
	if (sl_conn_of((uint32_t)index)->restricted != 0) {
		*err = SL_E_BUSY;        /* its connection's authorizer or progress block runs (R-K6) */
		return NULL;
	}
	if (readsDatabase && sl_conn_of((uint32_t)index)->backupDestinations != 0) {
		*err = SL_BACKUP_DESTINATION;
		return NULL;
	}
	return sl_slots[index].obj;
}

SL_API int
sl_session_attach(int64_t session, const char *table)
{
	int err = 0, rc;
	sqlite3_session *s;

	SL_ENTER();
	s = sessionOf(session, 1, &err);
	if (s == NULL) {
		SL_LEAVE();
		return err;
	}
	rc = sqlite3session_attach(s, table);
	SL_LEAVE();
	return rc;
}

SL_API int
sl_session_config(int64_t session, int enable, int indirect, sl_session_info *out)
{
	int err = 0;
	sqlite3_session *s;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	s = sessionOf(session, 0, &err);
	if (s == NULL) {
		SL_LEAVE();
		return err;
	}
	if (enable < -1 || enable > 1 || indirect < -1 || indirect > 1) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	out->enabled = sqlite3session_enable(s, enable) != 0;
	out->indirect = sqlite3session_indirect(s, indirect) != 0;
	out->isEmpty = sqlite3session_isempty(s) != 0;
	out->memoryUsed = sqlite3session_memory_used(s);
	out->changesetSize = sqlite3session_changeset_size(s);
	SL_LEAVE();
	return 0;
}

/* bytes SQLite allocated (n bytes at p, NULL for none) handed to out */
static void
own(sl_bytes *out, void *p, int n)
{
	out->owned = p;
	out->p = p != NULL ? p : (const void *)"";
	out->n = p != NULL && n > 0 ? (size_t)n : 0;
}

SL_API int
sl_session_changeset(int64_t session, int patchset, sl_bytes *out)
{
	int err = 0, rc, n = 0;
	void *p = NULL;
	sqlite3_session *s;
	sl_conn *c;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	s = sessionOf(session, 1, &err);
	if (s == NULL) {
		SL_LEAVE();
		return err;
	}
	c = sl_conn_of((uint32_t)sl_slot_find(session, SL_KIND_SESSION));
	c->collationRefused = 0;
	rc = patchset ? sqlite3session_patchset(s, &n, &p) : sqlite3session_changeset(s, &n, &p);
	if (c->collationRefused) {
		/* a collation of the image compared the rows' keys, outside an
		   operation: its comparisons answered 0, so the changeset may be
		   wrong; it is not given (the call only read the database, and its
		   enclosing transaction may commit) */
		c->collationRefused = 0;
		sl_disarm(c);
		if (rc == SQLITE_OK) {
			rc = SQLITE_ABORT;
		}
	}
	if (rc != SQLITE_OK) {
		sqlite3_free(p);
		SL_LEAVE();
		return rc;
	}
	own(out, p, n);
	SL_LEAVE();
	return 0;
}


/*** Changesets ***/

SL_API int
sl_changeset_invert(const uint8_t *p, size_t n, sl_bytes *out)
{
	int rc, size = 0;
	void *q = NULL;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	if (p == NULL && n != 0) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (n > INT_MAX) {
		SL_LEAVE();
		return SQLITE_TOOBIG;
	}
	rc = sqlite3changeset_invert((int)n, (void *)(uintptr_t)p, &size, &q);
	if (rc != SQLITE_OK) {
		sqlite3_free(q);
		SL_LEAVE();
		return rc;
	}
	own(out, q, size);
	SL_LEAVE();
	return 0;
}

SL_API int
sl_changeset_combine(const sl_bytes *inputs, size_t count, int patchset, sl_bytes *out)
{
	sqlite3_changegroup *g = NULL;
	int rc, size = 0;
	void *q = NULL;
	size_t i;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	for (i = 0; i < count; i++) {
		if (inputs[i].p == NULL && inputs[i].n != 0) {
			SL_LEAVE();
			return SL_E_OPTION;
		}
		if (inputs[i].n > INT_MAX) {
			SL_LEAVE();
			return SQLITE_TOOBIG;
		}
		/* every table of a changeset starts with 'T', of a patchset with 'P' */
		if (inputs[i].n != 0 && inputs[i].p[0] != (patchset ? 'P' : 'T')) {
			SL_LEAVE();
			return SQLITE_ERROR;
		}
	}
	rc = sqlite3changegroup_new(&g);
	for (i = 0; rc == SQLITE_OK && i < count; i++) {
		rc = sqlite3changegroup_add(g, (int)inputs[i].n, (void *)(uintptr_t)inputs[i].p);
	}
	if (rc == SQLITE_OK) {
		rc = sqlite3changegroup_output(g, &size, &q);
	}
	sqlite3changegroup_delete(g);
	if (rc != SQLITE_OK) {
		sqlite3_free(q);
		SL_LEAVE();
		return rc;
	}
	own(out, q, size);
	SL_LEAVE();
	return 0;
}

static int
opOf(int sqliteOp)
{
	switch (sqliteOp) {
	case SQLITE_INSERT: return SL_OP_INSERT;
	case SQLITE_UPDATE: return SL_OP_UPDATE;
	case SQLITE_DELETE: return SL_OP_DELETE;
	default: return 0;
	}
}

SL_API int
sl_changeset_decode(const uint8_t *p, size_t n, sl_change_sink sink, void *ctx)
{
	sqlite3_changeset_iter *it = NULL;
	sl_value *values = NULL;
	uint8_t *present = NULL;
	int capacity = 0, rc, rc2;

	SL_ENTER();
	if ((p == NULL && n != 0) || sink == NULL) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (n > INT_MAX) {
		SL_LEAVE();
		return SQLITE_TOOBIG;
	}
	rc = sqlite3changeset_start(&it, (int)n, (void *)(uintptr_t)p);
	if (rc != SQLITE_OK) {
		SL_LEAVE();
		return rc;
	}
	while ((rc = sqlite3changeset_next(it)) == SQLITE_ROW) {
		const char *table = NULL;
		int ncols = 0, op = 0, indirect = 0, i;
		sl_change change;

		rc = sqlite3changeset_op(it, &table, &ncols, &op, &indirect);
		if (rc != SQLITE_OK) {
			break;
		}
		if (ncols > capacity) {
			sl_value *grown = sqlite3_realloc64(values, (sqlite3_uint64)ncols * 2 * sizeof *values);
			uint8_t *bits = sqlite3_realloc64(present, (sqlite3_uint64)ncols);

			if (grown != NULL) {
				values = grown;
			}
			if (bits != NULL) {
				present = bits;
			}
			if (grown == NULL || bits == NULL) {
				rc = SQLITE_NOMEM;
				break;
			}
			capacity = ncols;
		}
		for (i = 0; i < ncols; i++) {
			sqlite3_value *before = NULL, *after = NULL;

			if (op != SQLITE_INSERT && sqlite3changeset_old(it, i, &before) != SQLITE_OK) {
				before = NULL;
			}
			if (op != SQLITE_DELETE && sqlite3changeset_new(it, i, &after) != SQLITE_OK) {
				after = NULL;
			}
			present[i] = (uint8_t)((before != NULL ? SL_VALUE_OLD : 0) | (after != NULL ? SL_VALUE_NEW : 0));
			if (sl_value_of(before, &values[i]) != 0 || sl_value_of(after, &values[ncols + i]) != 0) {
				rc = SQLITE_NOMEM;
				break;
			}
		}
		if (rc != SQLITE_OK) {
			break;
		}
		change.table = table != NULL ? table : "";
		change.tableBytes = strlen(change.table);
		change.op = opOf(op);
		change.indirect = indirect != 0;
		change.ncols = (uint32_t)ncols;
		change.oldValues = values;
		change.newValues = values + ncols;
		change.present = present;
		if (sink(ctx, &change) != 0) {
			rc = SL_E_NOMEM;
			break;
		}
	}
	rc2 = sqlite3changeset_finalize(it);
	sqlite3_free(values);
	sqlite3_free(present);
	SL_LEAVE();
	if (rc == SQLITE_DONE) {
		return rc2;              /* 0, or the error the iteration ended with */
	}
	return rc;
}


/*** Apply (SPEC 3.12) ***/

typedef struct {
	const char *const *tables;
	size_t count;
	const uint8_t *policy;
	sl_conflict_log log;
	void *ctx;
	sl_apply_result *out;
	int logging;
} sl_apply_ctx;

static int
applyFilter(void *p, const char *table)
{
	const sl_apply_ctx *a = p;
	size_t i;

	for (i = 0; i < a->count; i++) {
		if (a->tables[i] != NULL && sqlite3_stricmp(a->tables[i], table) == 0) {
			return 1;
		}
	}
	return 0;
}

static int
applyConflict(void *p, int type, sqlite3_changeset_iter *it)
{
	sl_apply_ctx *a = p;
	int policy = type >= 1 && type <= 5 ? a->policy[type] : SL_POLICY_ABORT;

	a->out->conflicts++;
	if (a->logging && a->log != NULL) {
		const char *table = "";
		int ncols = 0, op = 0, indirect = 0, r;

		if (type != SQLITE_CHANGESET_FOREIGN_KEY) {     /* that one names no row */
			if (sqlite3changeset_op(it, &table, &ncols, &op, &indirect) != SQLITE_OK || table == NULL) {
				table = "";
				op = 0;
			}
		}
		r = a->log(a->ctx, type, opOf(op), table, strlen(table));
		if (r == 0) {
			a->out->logged++;
		} else {
			a->out->flags |= r == 1 ? SL_APPLIED_LOG_FULL : SL_APPLIED_LOG_NOMEM;
			a->logging = 0;
		}
	}
	switch (policy) {
	case SL_POLICY_OMIT: return SQLITE_CHANGESET_OMIT;
	case SL_POLICY_REPLACE: return SQLITE_CHANGESET_REPLACE;
	default: return SQLITE_CHANGESET_ABORT;
	}
}

SL_API int
sl_changeset_apply(int64_t db, const uint8_t *p, size_t n, const char *const *tables, size_t count,
                   const uint8_t policy[6], uint32_t flags, uint32_t timeoutMs, sl_conflict_log log, void *ctx,
                   sl_apply_result *out)
{
	int err = 0, rc, t, fired, sqlFlags, poisoned, wrapped;
	sl_conn *c;
	sl_apply_ctx a;
	int64_t start;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	c = sl_conn_find(db, &err);
	if (c == NULL) {
		SL_LEAVE();
		return err;
	}
	if ((p == NULL && n != 0) || policy == NULL || (flags & ~(uint32_t)SL_APPLY_ALL) != 0
	    || (tables == NULL && count != 0)) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	for (t = 1; t <= 5; t++) {
		if (policy[t] > SL_POLICY_ABORT
		    || (policy[t] == SL_POLICY_REPLACE && t != SQLITE_CHANGESET_DATA && t != SQLITE_CHANGESET_CONFLICT)) {
			SL_LEAVE();
			return SL_E_OPTION;
		}
	}
	out->autocommitBefore = out->autocommitAfter = sqlite3_get_autocommit(c->db) != 0;
	if (c->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	if (n > INT_MAX) {
		SL_LEAVE();
		return SQLITE_TOOBIG;
	}
	a.tables = tables;
	a.count = count;
	a.policy = policy;
	a.log = log;
	a.ctx = ctx;
	a.out = out;
	a.logging = 1;
	sqlFlags = ((flags & SL_APPLY_NOSAVEPOINT) != 0 ? SQLITE_CHANGESETAPPLY_NOSAVEPOINT : 0)
	           | ((flags & SL_APPLY_INVERT) != 0 ? SQLITE_CHANGESETAPPLY_INVERT : 0)
	           | ((flags & SL_APPLY_IGNORENOOP) != 0 ? SQLITE_CHANGESETAPPLY_IGNORENOOP : 0)
	           | ((flags & SL_APPLY_FKNOACTION) != 0 ? SQLITE_CHANGESETAPPLY_FKNOACTION : 0);
	start = sl_clock_us();
	poisoned = c->poisoned;
	c->collationRefused = 0;
	/* the apply runs inside a savepoint of the plugin (SL_APPLY_SAVEPOINT)
	   that holds SQLite's own (changeset_apply): when a collation of the
	   image stops it, that savepoint undoes the apply whatever SQLite's own
	   cleanup did, and never one of the caller's, whatever its name (agy's
	   review of workflow 5, cbkit A4: ROLLBACK TO changeset_apply after
	   SQLite had released its own reached the caller's savepoint of that
	   name) */
	wrapped = (sqlFlags & SQLITE_CHANGESETAPPLY_NOSAVEPOINT) == 0
	          && sqlite3_exec(c->db, "SAVEPOINT " SL_APPLY_SAVEPOINT, NULL, NULL, NULL) == SQLITE_OK;
	sl_arm(c, 0, timeoutMs);
	rc = sqlite3changeset_apply_v2(c->db, (int)n, (void *)(uintptr_t)p, tables != NULL ? applyFilter : NULL,
	                               applyConflict, &a, NULL, NULL, sqlFlags);
	fired = c->deadlineFired;
	sl_disarm(c);
	if (c->collationRefused) {
		/* a collation of the image was asked outside an operation (agy u6
		   N2): it answered 0, and the apply was stopped (or must not stand) */
		c->collationRefused = 0;
		if (rc == SQLITE_OK) {
			rc = SQLITE_ABORT;
		}
		if (wrapped) {
			/* nothing of the apply stays to poison a transaction */
			sqlite3_exec(c->db, "ROLLBACK TO " SL_APPLY_SAVEPOINT, NULL, NULL, NULL);
			sqlite3_exec(c->db, "RELEASE " SL_APPLY_SAVEPOINT, NULL, NULL, NULL);
			wrapped = 0;
			if (out->autocommitBefore && !sqlite3_get_autocommit(c->db)) {
				sqlite3_exec(c->db, "ROLLBACK", NULL, NULL, NULL);
			}
			c->poisoned = poisoned;
		} else {
			c->poisoned = 1;    /* its writes stay in the transaction: no COMMIT */
		}
	}
	if (wrapped) {
		/* SQLite's own savepoint did the rest: an apply that failed was
		   rolled back by it; the release commits when the apply started
		   outside a transaction, as SQLite's own release did */
		if (rc != SQLITE_OK) {
			sqlite3_exec(c->db, "ROLLBACK TO " SL_APPLY_SAVEPOINT, NULL, NULL, NULL);
		}
		t = sqlite3_exec(c->db, "RELEASE " SL_APPLY_SAVEPOINT, NULL, NULL, NULL);
		if (t != SQLITE_OK && rc == SQLITE_OK) {
			rc = t;
		}
	}
	out->elapsedUs = (uint64_t)(sl_clock_us() - start);
	out->autocommitAfter = sqlite3_get_autocommit(c->db) != 0;
	if ((rc & 0xFF) == SQLITE_INTERRUPT && fired) {
		out->flags |= SL_APPLIED_DEADLINE;
		sl_stat[SL_STAT_TIMEOUTS]++;
		rc = SL_TIMEOUT;
	}
	SL_LEAVE();
	return rc;
}
