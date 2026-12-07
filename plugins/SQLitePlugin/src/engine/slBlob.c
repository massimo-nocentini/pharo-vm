/* slBlob.c -- backups, blob I/O, serialize and deserialize (SPEC 3.10.7)
 * of the SQLitePlugin's engine.
 *
 * Backups: a backup handle has two parents, the destination (A) and the
 * source (B), and is on both child lists, so closing either connection
 * finishes it first (SPEC 3.5).  While it is live its destination counts it
 * in backupDestinations and refuses every call that runs SQL or SQLite I/O
 * (SL_BACKUP_DESTINATION, CS-M1: using the destination between two steps
 * made the next sqlite3_backup_step dereference NULL); a backup init in
 * either role on such a connection is refused too.  A step that answers
 * DONE or a fatal error ends that: the engine calls sqlite3_backup_finish at
 * once and keeps the slot as a finished husk that answers the same code,
 * remaining and page count to later steps, so the destination is usable
 * before the image releases the handle.  Finishing later would not be safe:
 * sqlite3_backup_finish rolls back the destination's B-tree (p->pDest) even
 * after DONE, and a deserialize (or a DETACH) of that schema in between
 * frees it (heap-use-after-free under ASan, found by gluetest's random
 * calls in work package 6).  A step copies 1..1024 pages: a whole database
 * in one call (-1) would be one uninterruptible call with no progress
 * callback (CS-m13, CS-m14); 1024 pages are at most 64 MiB.
 *
 * Blobs: offsets and counts are checked against INT_MAX in 64 bits before
 * the casts (CS-m13); the ranges inside the blob are SQLite's to answer (1
 * past the end, "blobs cannot grow"; 4 SQLITE_ABORT once the row changed).
 *
 * Serialize: sqlite3_serialize with SQLITE_SERIALIZE_NOCOPY first, which
 * answers the live buffer of a deserialized (memdb) database, copied once
 * by the glue (CP-M4 b); otherwise SQLite's own copy, freed after the glue
 * copied it.  Deserialize: the bytes are copied into an sqlite3_malloc64
 * buffer (counted by the heap limit) that SQLite owns from the call on
 * whatever it answers (FREEONCLOSE, rule R13, CS-M5).  Its schema must be
 * main or an attached one (SQLite answers SQLITE_ERROR for temp and for an
 * unknown name); the engine checks that first, so no copy is made for
 * nothing.  sqlite3_deserialize reopens the
 * schema with an internal "ATTACH x AS <schema>", which the authorizer
 * would refuse while ATTACH is off (section 10, Q2): the connection's
 * internalAttach flag lets that one through.
 */

#include <limits.h>
#include <string.h>

#include "slPrivate.h"

SL_API void
sl_bytes_free(sl_bytes *b)
{
	sqlite3_free(b->owned);
	b->owned = NULL;
	b->p = NULL;
	b->n = 0;
}


/*** Backups ***/

SL_API int64_t
sl_backup_init(int64_t dst, const char *dName, int64_t src, const char *sName)
{
	int err = 0, rc;
	sl_conn *d, *s;
	sqlite3_backup *b;
	int64_t h;

	SL_ENTER();
	d = sl_conn_find(dst, &err);
	s = d != NULL ? sl_conn_find(src, &err) : NULL;
	if (d == NULL || s == NULL) {
		SL_LEAVE();
		return err;
	}
	if (d == s || dName == NULL || sName == NULL) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (d->backupDestinations != 0 || s->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	if ((rc = sl_table_reserve()) != 0) {
		SL_LEAVE();
		return rc;
	}
	b = sqlite3_backup_init(d->db, dName, s->db, sName);
	if (b == NULL) {
		rc = sqlite3_errcode(d->db);
		SL_LEAVE();
		return rc != SQLITE_OK ? rc : SQLITE_ERROR;
	}
	h = sl_slot_new(SL_KIND_BACKUP, b, d->index + 1, s->index + 1);
	SL_LEAVE();
	return h;
}

static int
fatal(int rc)
{
	int primary = rc & 0xFF;

	return primary != SQLITE_OK && primary != SQLITE_BUSY && primary != SQLITE_LOCKED;
}

SL_API int
sl_backup_step(int64_t backup, int64_t pages, sl_backup_info *out)
{
	int64_t index, start;
	sl_slot *s;
	int rc;

	SL_ENTER();
	memset(out, 0, sizeof *out);
	index = sl_slot_find(backup, SL_KIND_BACKUP);
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	if (pages < 1 || pages > 1024) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	start = sl_clock_us();
	s = &sl_slots[index];
	if (!s->finished && (sl_conn_restricted(sl_conn_of((uint32_t)index)) != 0
	                     || sl_conn_restricted(sl_slots[s->parentB - 1].obj) != 0)) {
		/* the authorizer or progress block of either connection runs: a
		   step reads the source and writes the destination (SQLite's rule,
		   R-K6) */
		SL_LEAVE();
		return SL_E_BUSY;
	}
	if (s->finished) {           /* finished by an earlier step: its answer again */
		out->remaining = s->backupRemaining;
		out->pageCount = s->backupPages;
		SL_LEAVE();
		return s->backupCode;
	}
	rc = sqlite3_backup_step(s->obj, (int)pages);
	out->remaining = sqlite3_backup_remaining(s->obj);
	out->pageCount = sqlite3_backup_pagecount(s->obj);
	if (fatal(rc)) {
		/* DONE or an error: finished now, while the destination is as the
		   backup left it (see the header) */
		sqlite3_backup_finish(s->obj);
		s->obj = NULL;
		s->finished = 1;
		s->backupCode = rc;
		s->backupRemaining = out->remaining;
		s->backupPages = out->pageCount;
		sl_conn_of((uint32_t)index)->backupDestinations--;
	}
	out->elapsedUs = (uint64_t)(sl_clock_us() - start);
	SL_LEAVE();
	return rc;
}


/*** Blobs ***/

SL_API int64_t
sl_blob_open(int64_t db, const char *schema, const char *table, const char *column, int64_t rowid, int writable)
{
	int err = 0, rc;
	sl_conn *c = sl_conn_find(db, &err);
	sqlite3_blob *b = NULL;
	int64_t h;

	SL_ENTER();
	if (c == NULL) {
		SL_LEAVE();
		return err;
	}
	if (schema == NULL || table == NULL || column == NULL) {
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
	rc = sqlite3_blob_open(c->db, schema, table, column, rowid, writable ? 1 : 0, &b);
	if (rc != SQLITE_OK) {
		sqlite3_blob_close(b);        /* NULL after a failure; harmless */
		SL_LEAVE();
		return rc;
	}
	h = sl_slot_new(SL_KIND_BLOB, b, c->index + 1, 0);
	SL_LEAVE();
	return h;
}

/* the blob of a live handle and its connection, after the range check */
static int64_t
blobFor(int64_t blob, int64_t offset, int64_t count, sl_conn **c)
{
	int64_t index = sl_slot_find(blob, SL_KIND_BLOB);

	if (index < 0) {
		return index;
	}
	if (offset < 0 || count < 0 || offset > INT_MAX || count > INT_MAX - offset) {
		return SL_E_RANGE;
	}
	*c = sl_conn_of((uint32_t)index);
	if ((*c)->restricted != 0) {
		return SL_E_BUSY;        /* its connection's authorizer or progress block runs (R-K6) */
	}
	return (*c)->backupDestinations != 0 ? SL_BACKUP_DESTINATION : index;
}

SL_API int
sl_blob_read(int64_t blob, int64_t offset, void *dst, int64_t count)
{
	sl_conn *c = NULL;
	int64_t index;
	int rc;

	SL_ENTER();
	index = blobFor(blob, offset, count, &c);
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	rc = sqlite3_blob_read(sl_slots[index].obj, dst, (int)count, (int)offset);
	SL_LEAVE();
	return rc;
}

SL_API int
sl_blob_write(int64_t blob, int64_t offset, const void *src, int64_t count)
{
	sl_conn *c = NULL;
	int64_t index;
	int rc;

	SL_ENTER();
	index = blobFor(blob, offset, count, &c);
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	rc = sqlite3_blob_write(sl_slots[index].obj, src, (int)count, (int)offset);
	SL_LEAVE();
	return rc;
}

SL_API int
sl_blob_info(int64_t blob, int reopen, int64_t rowid, int *reopenCode, int64_t *bytes)
{
	sl_conn *c = NULL;
	int64_t index;

	SL_ENTER();
	*reopenCode = 0;
	*bytes = 0;
	index = sl_slot_find(blob, SL_KIND_BLOB);
	if (index < 0) {
		SL_LEAVE();
		return (int)index;
	}
	if (reopen) {
		c = sl_conn_of((uint32_t)index);
		if (c->restricted != 0) {
			SL_LEAVE();
			return SL_E_BUSY;    /* a reopen runs a statement (R-K6) */
		}
		if (c->backupDestinations != 0) {
			SL_LEAVE();
			return SL_BACKUP_DESTINATION;
		}
		*reopenCode = sqlite3_blob_reopen(sl_slots[index].obj, rowid);
	}
	*bytes = sqlite3_blob_bytes(sl_slots[index].obj);
	SL_LEAVE();
	return 0;
}


/*** Images ***/

SL_API int
sl_serialize(int64_t db, const char *schema, sl_bytes *out)
{
	int err = 0;
	sl_conn *c = sl_conn_find(db, &err);
	sqlite3_int64 size = -1;
	unsigned char *p;

	SL_ENTER();
	memset(out, 0, sizeof *out);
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
	if (sqlite3_db_filename(c->db, schema) == NULL) {
		SL_LEAVE();
		return SQLITE_ERROR;          /* no such schema */
	}
	p = sqlite3_serialize(c->db, schema, &size, SQLITE_SERIALIZE_NOCOPY);
	if (p != NULL) {                  /* a memdb database: its live buffer, no C copy */
		out->p = p;
		out->n = (size_t)size;
		SL_LEAVE();
		return 0;
	}
	p = sqlite3_serialize(c->db, schema, &size, 0);
	if (p == NULL) {
		SL_LEAVE();
		if (size == 0) {              /* an empty image (sqlite3_malloc64(0) is NULL) */
			out->p = (const uint8_t *)"";
			return 0;
		}
		return size < 0 ? SQLITE_ERROR : SQLITE_NOMEM;
	}
	out->p = p;
	out->n = (size_t)size;
	out->owned = p;
	SL_LEAVE();
	return 0;
}

SL_API int
sl_deserialize(int64_t db, const char *schema, const uint8_t *p, size_t n, int readOnly)
{
	int err = 0, rc;
	sl_conn *c = sl_conn_find(db, &err);
	unsigned char *copy;
	unsigned flags;

	SL_ENTER();
	if (c == NULL) {
		SL_LEAVE();
		return err;
	}
	if (schema == NULL || (p == NULL && n != 0)) {
		SL_LEAVE();
		return SL_E_OPTION;
	}
	if (c->backupDestinations != 0) {
		SL_LEAVE();
		return SL_BACKUP_DESTINATION;
	}
	if (sqlite3_stricmp(schema, "temp") == 0 || sqlite3_db_filename(c->db, schema) == NULL) {
		SL_LEAVE();
		return SQLITE_ERROR;          /* as SQLite answers, without the copy */
	}
	if (n > (size_t)INT64_MAX - 1) {
		SL_LEAVE();
		return SQLITE_TOOBIG;
	}
	copy = sqlite3_malloc64(n == 0 ? 1 : (sqlite3_uint64)n);
	if (copy == NULL) {
		SL_LEAVE();
		return SQLITE_NOMEM;
	}
	if (n != 0) {
		memcpy(copy, p, n);
	}
	flags = SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_RESIZEABLE | (readOnly ? SQLITE_DESERIALIZE_READONLY : 0);
	c->internalAttach = 1;
	rc = sqlite3_deserialize(c->db, schema, copy, (sqlite3_int64)n, (sqlite3_int64)n, flags);   /* R13: owned by SQLite */
	c->internalAttach = 0;
	SL_LEAVE();
	return rc;
}
