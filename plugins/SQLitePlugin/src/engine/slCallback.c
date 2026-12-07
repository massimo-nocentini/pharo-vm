/* slCallback.c -- the image's blocks inside SQLite (Phase 2 SPEC 4.4, 4.5):
 * application-defined scalar, aggregate and window functions, collations,
 * an authorizer after the plugin's own and a rate-limited progress block,
 * each asking the image through the callback kit (plugins/CallbackKit,
 * cbk.h: no VM header here).  The glue runs a prepare or a fetch of a
 * connection that calls back as a kit operation, on a stack of its own
 * (sl_prepare_op, sl_fetch_op set the connection's op); a callback below
 * asks the image with cbk_call, which switches back to the primitive, and
 * the image's answer comes back here when the image sends the primitive
 * again.  The block runs in the caller's Process.
 *
 * A registration keeps the image's registry index of the block (the tag,
 * R-K5) and its connection in a small record that SQLite frees with the
 * function or collation (xDestroy).  The first registration sets the
 * connection's callsBack for good: from then on its prepares and steps take
 * the kit path when the image gives an op (DC-6), and the commit hook below
 * guards its transactions.
 *
 * Requests (the values cbk_call passes; the image's registry entry
 * evaluates them with valueWithArguments:):
 *   scalar function   the arguments
 *   aggregate, window {SL_AGG_STEP, FINAL, VALUE or INVERSE. the group's id.
 *                     the arguments (STEP and INVERSE)}; the group's id is
 *                     an int64 >= 1 kept in sqlite3_aggregate_context (0 for
 *                     a group that saw no row), so that the image keeps the
 *                     accumulators by id (DC-33): STEP and INVERSE answer
 *                     nil (any value is ignored), FINAL and VALUE the result
 *   collation         {a. b}: two Strings (UTF-8 decoded); answers an
 *                     Integer whose sign is the order
 *   authorizer        {action code. arg1. arg2. database. trigger or view}
 *                     (Strings or nil); answers 0 ok, 1 deny, 2 ignore
 *                     (else deny)
 *   progress          {microseconds of SQLite time in this call. progress
 *                     callbacks in this call}; answers false to stop (the
 *                     statement ends with SQLITE_INTERRUPT), anything else
 *                     to continue
 * Arguments: INTEGER an Integer, FLOAT a Float, TEXT a String (or, in the
 * fetch's raw text mode, a ByteArray of its UTF-8), BLOB a ByteArray, NULL
 * nil.  Results: nil, an Integer (int64), a Float, a String (UTF-8
 * encoded), a ByteArray, a Boolean (1 or 0).
 *
 * The state of the call (DC-30, DC-31): every callback saves the
 * connection's call state (the deadline, the statement, the operation,
 * the progress block's next time, the abort flags), clears it while the
 * image runs (a statement the block runs arms its own), and restores it
 * when the image answers: a stack of saved states, one per pending
 * callback, nested as the image nests its statements.  When the call has a
 * deadline or a progress block, the time the image took is added to both,
 * so that a timeout counts SQLite's time only; the fetch's time slice
 * counts wall time (slStmt.c).
 *
 * Failures: a callback whose cbk_call does not answer (the image's block
 * failed and the image closes the operation, a bad answer, no operation)
 * makes a function answer an error (the step fails, and the kit's close
 * discards it), the authorizer deny, the progress handler stop.  A
 * collation cannot fail in SQLite: it answers 0 from then on and the
 * connection's progress handler stops the statement at its next check
 * (critique finding 37); where no opcode runs for long (the VDBE sorter,
 * which only compares), after SL_ZERO_COMPARES zeros without a progress
 * check it calls sqlite3_interrupt, which stops every running statement of
 * the connection (documented).  A statement that writes may still reach its
 * end between two checks with an index ordered by those zeros: the
 * connection is then poisoned, and the commit hook turns the COMMIT of
 * that transaction into a ROLLBACK (SQLITE_CONSTRAINT_COMMITHOOK); a
 * rollback, or the end of the transaction, clears it.
 *
 * A callback that runs outside an operation (a call on such a connection
 * without the kit: a changeset apply, a blob open, a session, a reset or
 * finalize that ends a group) cannot ask the image: a function answers an
 * error, a final NULL, a collation 0 (the statement is stopped as above),
 * the authorizer SQLITE_DENY, and the progress block is skipped.
 */

#include <string.h>

#include "slPrivate.h"
#include "cbk.h"

/* Comparisons answered 0, after a collation failed, with no progress check
   in between: well above what 1000 opcodes of b-tree seeks compare (about
   64 each), so only one opcode that runs for long (the sorter) gets there */
#define SL_ZERO_COMPARES (1u << 18)

/* The kinds a function's result may take */
#define SL_RESULT_KINDS (CBK_ACCEPT(CBK_NIL) | CBK_ACCEPT(CBK_BOOL) | CBK_ACCEPT(CBK_INT) | CBK_ACCEPT(CBK_FLOAT) \
                         | CBK_ACCEPT(CBK_UTF8) | CBK_ACCEPT(CBK_BYTES))
#define SL_LOCAL_ARGS 8
#define SL_MAX_GROUP_ID ((INT64_C(1) << 60) - 1)

/* A registration: what SQLite hands back to the callbacks (user data) */
typedef struct {
	sl_conn *c;
	int32_t tag;
} sl_cb;

#ifdef SL_TESTING
static unsigned interrupts;

SL_API unsigned
sl_test_interrupts(void)
{
	return interrupts;
}

SL_API uint32_t
sl_test_live_ops(void)
{
	return sl_live_ops;
}
#endif


/*** Asking the image ***/

/* The state of the call that runs SQLite on a connection, saved by each
   callback (slPrivate.h: from op to zeroCompares, and the deadline) */
typedef struct {
	int64_t deadlineUs, current, imageUs, armedUs, progressDueUs;
	int deadlineFired, abortRequested, userInterrupted, interruptSent, resetting;
	uint32_t callbacks, textMode, zeroCompares;
	struct cbk_op *op;
} sl_call_state;

static void
saveState(const sl_conn *c, sl_call_state *s)
{
	s->deadlineUs = c->deadlineUs;
	s->current = c->current;
	s->imageUs = c->imageUs;
	s->armedUs = c->armedUs;
	s->progressDueUs = c->progressDueUs;
	s->deadlineFired = c->deadlineFired;
	s->abortRequested = c->abortRequested;
	s->userInterrupted = c->userInterrupted;
	s->interruptSent = c->interruptSent;
	s->resetting = c->resetting;
	s->callbacks = c->callbacks;
	s->textMode = c->textMode;
	s->zeroCompares = c->zeroCompares;
	s->op = c->op;
}

static void
restoreState(sl_conn *c, const sl_call_state *s)
{
	c->deadlineUs = s->deadlineUs;
	c->current = s->current;
	c->imageUs = s->imageUs;
	c->armedUs = s->armedUs;
	c->progressDueUs = s->progressDueUs;
	c->deadlineFired = s->deadlineFired;
	c->abortRequested = s->abortRequested;
	c->userInterrupted = s->userInterrupted;
	c->interruptSent = s->interruptSent;
	c->resetting = s->resetting;
	c->callbacks = s->callbacks;
	c->textMode = s->textMode;
	c->zeroCompares = s->zeroCompares;
	c->op = s->op;
}

/* cbk_call on behalf of c's running operation, with the call state saved,
   cleared while the image runs and restored after; restricted: SQLite's
   rule that the callback must not use its connection (the authorizer, the
   progress handler) is enforced meanwhile (SL_E_BUSY).  Answers cbk_call's
   status, CBK_ABORT without an operation. */
static int
askImage(sl_conn *c, int32_t tag, const cbk_value *args, int nargs, uint32_t accept, cbk_value *answer,
         int restricted)
{
	struct cbk_op *op = c->op;
	sl_call_state saved;
	int64_t t0 = 0, t = 0;
	int timed, rc;
#ifdef SL_TESTING
	unsigned depth;
#endif

	if (op == NULL) {
		return CBK_ABORT;
	}
	timed = c->deadlineUs != 0 || c->progressDueUs != 0;
	saveState(c, &saved);
	c->deadlineUs = 0;
	c->current = 0;
	c->imageUs = 0;
	c->armedUs = 0;
	c->progressDueUs = 0;
	c->deadlineFired = 0;
	c->abortRequested = 0;
	c->userInterrupted = 0;
	c->interruptSent = 0;
	c->resetting = 0;
	c->callbacks = 0;
	c->zeroCompares = 0;
	c->op = NULL;
	if (restricted) {
		c->restricted++;
	}
#ifdef SL_TESTING
	/* the engine calls the image makes are not nested in this one */
	depth = sl_depth;
	sl_depth = 0;
#endif
	if (timed) {
		t0 = sl_clock_us();
	}
	rc = cbk_call(op, tag, args, nargs, accept, answer);
	if (timed) {
		t = sl_clock_us() - t0;
	}
#ifdef SL_TESTING
	sl_depth = depth;
#endif
	if (restricted) {
		c->restricted--;
	}
	restoreState(c, &saved);
	if (timed) {
		/* the image's time does not count against the deadline, nor the
		   progress block's period (DC-31) */
		if (c->deadlineUs != 0) {
			c->deadlineUs += t;
		}
		if (c->progressDueUs != 0) {
			c->progressDueUs += t;
		}
		c->imageUs += t;
	}
	return rc;
}

static void
textValue(cbk_value *v, const void *p, size_t n)
{
	v->kind = CBK_UTF8;
	v->u.s.p = p;
	v->u.s.n = n;
}

static void
textOrNil(cbk_value *v, const char *s)
{
	if (s == NULL) {
		v->kind = CBK_NIL;
	} else {
		textValue(v, s, strlen(s));
	}
}

static void
intValue(cbk_value *v, int64_t i)
{
	v->kind = CBK_INT;
	v->u.i = i;
}

/* An argument of SQLite as a value of the kit: 0, or 1 when SQLite could
   not give the text or blob (no memory) */
static int
argumentValue(const sl_conn *c, sqlite3_value *v, cbk_value *out)
{
	const void *p;
	size_t n;

	memset(out, 0, sizeof *out);
	switch (sqlite3_value_type(v)) {
	case SQLITE_INTEGER:
		intValue(out, sqlite3_value_int64(v));
		return 0;
	case SQLITE_FLOAT:
		out->kind = CBK_FLOAT;
		out->u.d = sqlite3_value_double(v);
		return 0;
	case SQLITE_TEXT:
		p = sqlite3_value_text(v);
		n = (size_t)sqlite3_value_bytes(v);
		if (p == NULL) {
			return 1;
		}
		textValue(out, p, n);
		if (c->textMode == SL_TEXT_RAW) {
			out->kind = CBK_BYTES;
		}
		return 0;
	case SQLITE_BLOB:
		p = sqlite3_value_blob(v);
		n = (size_t)sqlite3_value_bytes(v);
		if (p == NULL) {
			if (n != 0) {
				return 1;
			}
			p = "";
		}
		out->kind = CBK_BYTES;
		out->u.s.p = p;
		out->u.s.n = n;
		return 0;
	default:
		out->kind = CBK_NIL;
		return 0;
	}
}

/* The image's answer as the function's result (the bytes copied: they are
   the operation's until its next call) */
static void
setResult(sqlite3_context *ctx, const cbk_value *a)
{
	switch (a->kind) {
	case CBK_NIL:
		sqlite3_result_null(ctx);
		break;
	case CBK_BOOL:
	case CBK_INT:
		sqlite3_result_int64(ctx, a->u.i);
		break;
	case CBK_FLOAT:
		sqlite3_result_double(ctx, a->u.d);
		break;
	case CBK_UTF8:
		sqlite3_result_text64(ctx, a->u.s.n != 0 ? a->u.s.p : "", (sqlite3_uint64)a->u.s.n, SQLITE_TRANSIENT,
		                      SQLITE_UTF8);
		break;
	case CBK_BYTES:
		sqlite3_result_blob64(ctx, a->u.s.n != 0 ? a->u.s.p : "", (sqlite3_uint64)a->u.s.n, SQLITE_TRANSIENT);
		break;
	default:
		sqlite3_result_error(ctx, "the Smalltalk function answered a value SQLite cannot take", -1);
		break;
	}
}


/*** Functions ***/

/* A scalar function (what 0) or a callback of an aggregate (SL_AGG_*) */
static void
callFunction(sqlite3_context *ctx, int what, int argc, sqlite3_value **argv)
{
	sl_cb *cb = sqlite3_user_data(ctx);
	sl_conn *c = cb->c;
	cbk_value local[SL_LOCAL_ARGS], *args = local, answer;
	int64_t id = 0, *group;
	int n = 0, i, total, rc;

	if (c->op == NULL) {
		if (what == SL_AGG_FINAL) {
			sqlite3_result_null(ctx);      /* a reset or finalize ends a group: the image drops its accumulators */
		} else {
			sqlite3_result_error(ctx, "a Smalltalk function runs only in a prepare or a step that the image runs with an operation", -1);
		}
		return;
	}
	if (what == SL_AGG_FINAL
	    && (c->resetting || c->deadlineFired || c->userInterrupted || c->abortRequested || cbk_aborting(c->op)
	        || sqlite3_is_interrupted(c->db))) {
		/* the statement ends abnormally (the fetch resets it after a bad
		   UTF-8 row or an abort, a timeout, the progress block's false, a
		   failed collation, a close of the operation, an interrupt): the
		   group's result is not used, and the image's final block, whose
		   error would replace the real one, is not asked (agy u6 A3).  A
		   runtime SQL error inside the step sets none of these: there
		   SQLite's halt calls final as usual (documented) */
		sqlite3_result_null(ctx);
		return;
	}
	if (what != 0) {
		group = sqlite3_aggregate_context(ctx, what == SL_AGG_STEP || what == SL_AGG_INVERSE ? (int)sizeof *group : 0);
		if (group == NULL && (what == SL_AGG_STEP || what == SL_AGG_INVERSE)) {
			sqlite3_result_error_nomem(ctx);
			return;
		}
		if (group != NULL && *group == 0) {
			c->nextAggregateId = c->nextAggregateId >= SL_MAX_GROUP_ID ? 1 : c->nextAggregateId + 1;
			*group = c->nextAggregateId;
		}
		id = group != NULL ? *group : 0;
	}
	total = argc + (what != 0 ? 2 : 0);
	if (total > SL_LOCAL_ARGS) {
		args = sqlite3_malloc64((sqlite3_uint64)total * sizeof *args);
		if (args == NULL) {
			sqlite3_result_error_nomem(ctx);
			return;
		}
	}
	if (what != 0) {
		intValue(&args[n++], what);
		intValue(&args[n++], id);
	}
	for (i = 0; i < argc; i++) {
		if (argumentValue(c, argv[i], &args[n++]) != 0) {
			if (args != local) {
				sqlite3_free(args);
			}
			sqlite3_result_error_nomem(ctx);
			return;
		}
	}
	rc = askImage(c, cb->tag, args, n, SL_RESULT_KINDS, &answer, 0);
	if (args != local) {
		sqlite3_free(args);
	}
	if (rc != CBK_OK) {
		sqlite3_result_error(ctx, "the Smalltalk function did not answer", -1);
	} else if (what == 0 || what == SL_AGG_FINAL || what == SL_AGG_VALUE) {
		setResult(ctx, &answer);
	}
}

static void
scalarFunction(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
	callFunction(ctx, 0, argc, argv);
}

static void
aggregateStep(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
	callFunction(ctx, SL_AGG_STEP, argc, argv);
}

static void
aggregateFinal(sqlite3_context *ctx)
{
	callFunction(ctx, SL_AGG_FINAL, 0, NULL);
}

static void
aggregateValue(sqlite3_context *ctx)
{
	callFunction(ctx, SL_AGG_VALUE, 0, NULL);
}

static void
aggregateInverse(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
	callFunction(ctx, SL_AGG_INVERSE, argc, argv);
}


/*** Collations ***/

/* 1 when the statement the call runs only reads (a collation that fails in
   it cannot leave a misordered index behind) */
static int
currentReadsOnly(const sl_conn *c)
{
	int64_t index;

	if (c->current == 0) {
		return 0;
	}
	index = sl_slot_find(c->current, SL_KIND_STATEMENT);
	return index >= 0 && sqlite3_stmt_readonly(sl_slots[index].obj) != 0;
}

static int
collate(void *p, int na, const void *a, int nb, const void *b)
{
	sl_cb *cb = p;
	sl_conn *c = cb->c;
	cbk_value args[2], answer;

	if (!c->abortRequested) {
		textValue(&args[0], na > 0 ? a : "", na > 0 ? (size_t)na : 0);
		textValue(&args[1], nb > 0 ? b : "", nb > 0 ? (size_t)nb : 0);
		if (askImage(c, cb->tag, args, 2, CBK_ACCEPT(CBK_INT), &answer, 0) == CBK_OK) {
			return answer.u.i < 0 ? -1 : answer.u.i > 0;
		}
		/* no answer: 0 from now on, and the progress handler stops the
		   statement at its next check (critique finding 37) */
		c->abortRequested = 1;
		if (c->op == NULL && c->current == 0) {
			/* outside an operation (a session's changeset, a changeset
			   apply: they run without the kit, agy u6 N2): the image could
			   not be asked at all; the caller undoes the call
			   (slSession.c), so nothing of it stays to poison */
			c->collationRefused = 1;
		} else if (!currentReadsOnly(c)) {
			c->poisoned = 1;
		}
	}
	if (++c->zeroCompares >= SL_ZERO_COMPARES && !c->interruptSent) {
		sl_cb_zero_compares(c);
	}
	return 0;
}

/* The operations of one connection form a LIFO group of the kit: a close
   of an operation while one nested in it on the same connection is live
   is refused (PrimErrInappropriate).  SQLite's nested statements must end
   innermost first: an outer statement that unwinds while an inner one is
   still running cannot roll its statement journal back, and both would
   keep their writes */
SL_API void
sl_cb_lifo(sl_conn *c, struct cbk_op *op)
{
	cbk_set_lifo_group(op, (uint64_t)c->index + 1);
}

SL_API int
sl_cb_aborting(struct cbk_op *op)
{
	return op != NULL && cbk_aborting(op);
}

SL_API void
sl_cb_zero_compares(sl_conn *c)
{
	c->interruptSent = 1;
#ifdef SL_TESTING
	interrupts++;
#endif
	sqlite3_interrupt(c->db);   /* R4: the sorter, where no progress check runs (SPEC 4.4) */
}

/* A COMMIT after a collation failed in a write of the transaction becomes a
   ROLLBACK; the rollback (any) clears the mark */
static int
commitHook(void *p)
{
	const sl_conn *c = p;

	return c->poisoned != 0;
}

static void
rollbackHook(void *p)
{
	sl_conn *c = p;

	c->poisoned = 0;
}

/* The connection calls back from now on */
static void
callsBack(sl_conn *c)
{
	if (!c->callsBack) {
		c->callsBack = 1;
		sqlite3_commit_hook(c->db, commitHook, c);
		sqlite3_rollback_hook(c->db, rollbackHook, c);
	}
}


/*** The authorizer and the progress block ***/

SL_API int
sl_cb_authorize(sl_conn *c, int action, const char *arg1, const char *arg2, const char *dbName, const char *trigger)
{
	cbk_value args[5], answer;

	if (c->op == NULL) {
		return SQLITE_DENY;          /* the image's policy cannot be asked: refused */
	}
	intValue(&args[0], action);
	textOrNil(&args[1], arg1);
	textOrNil(&args[2], arg2);
	textOrNil(&args[3], dbName);
	textOrNil(&args[4], trigger);
	if (askImage(c, c->authorizerTag, args, 5, CBK_ACCEPT(CBK_INT), &answer, 1) != CBK_OK) {
		return SQLITE_DENY;
	}
	switch (answer.u.i) {
	case SL_AUTH_OK: return SQLITE_OK;
	case SL_AUTH_IGNORE: return SQLITE_IGNORE;
	default: return SQLITE_DENY;
	}
}

SL_API int
sl_cb_progress(sl_conn *c, int64_t now)
{
	cbk_value args[2], answer;
	int rc;

	if (c->op == NULL || c->progressTag == 0) {
		c->progressDueUs = 0;        /* not in this call */
		return 0;
	}
	intValue(&args[0], now - c->armedUs - c->imageUs);
	intValue(&args[1], c->callbacks);
	rc = askImage(c, c->progressTag, args, 2, CBK_ACCEPT(CBK_BOOL) | CBK_ACCEPT(CBK_NIL), &answer, 1);
	if (c->progressDueUs != 0) {
		c->progressDueUs = sl_clock_us() + c->progressPeriodUs;
	}
	if (rc != CBK_OK) {
		return 1;
	}
	if (answer.kind == CBK_BOOL && answer.u.i == 0) {
		c->userInterrupted = 1;
		return 1;
	}
	return 0;
}


/*** Registrations ***/

/* The plugin's linear-time functions (slFunc.c): neither replaced nor
   removed, or SQLite's quadratic built-ins would come back (CS-M10) */
static int
ownFunction(const char *name, int nArg)
{
	static const struct { const char *name; int nArg; } own[] = {
		{ "instr", 2 }, { "replace", 3 }, { "ltrim", 2 }, { "rtrim", 2 }, { "trim", 2 }, { "unhex", 2 }
	};
	size_t i;

	for (i = 0; i < sizeof own / sizeof own[0]; i++) {
		if (own[i].nArg == nArg && sqlite3_stricmp(own[i].name, name) == 0) {
			return 1;
		}
	}
	return 0;
}

SL_API int
sl_create_function(int64_t db, const char *name, int nArg, uint32_t flags, int kind, int32_t tag)
{
	int err = 0, rc, rep;
	sl_conn *c = sl_conn_find(db, &err);
	sl_cb *cb;

	if (c == NULL) {
		return err;
	}
	if (name == NULL || kind < SL_FUNC_SCALAR || kind > SL_FUNC_WINDOW || (flags & ~(uint32_t)SL_FUNC_FLAGS) != 0
	    || nArg < -1 || nArg > 1000 || tag < 0 || ownFunction(name, nArg)) {
		return SL_E_OPTION;
	}
	if (tag == 0) {
		/* every kind of function of that name and arity goes */
		return sqlite3_create_function_v2(c->db, name, nArg, SQLITE_UTF8, NULL, NULL, NULL, NULL, NULL);
	}
	/* DC-28: an untrusted schema (views, triggers, CHECK constraints,
	   indexes) cannot call the image unless the image says the function is
	   innocuous */
	rep = SQLITE_UTF8 | ((flags & SL_FUNC_DETERMINISTIC) != 0 ? SQLITE_DETERMINISTIC : 0)
	      | ((flags & SL_FUNC_INNOCUOUS) != 0 ? SQLITE_INNOCUOUS : SQLITE_DIRECTONLY);
	cb = sqlite3_malloc64(sizeof *cb);
	if (cb == NULL) {
		return SQLITE_NOMEM;
	}
	cb->c = c;
	cb->tag = tag;
	/* SQLite frees cb with the function, or at once when it refuses it */
	switch (kind) {
	case SL_FUNC_SCALAR:
		rc = sqlite3_create_function_v2(c->db, name, nArg, rep, cb, scalarFunction, NULL, NULL, sqlite3_free);
		break;
	case SL_FUNC_AGGREGATE:
		rc = sqlite3_create_function_v2(c->db, name, nArg, rep, cb, NULL, aggregateStep, aggregateFinal,
		                                sqlite3_free);
		break;
	default:
		rc = sqlite3_create_window_function(c->db, name, nArg, rep, cb, aggregateStep, aggregateFinal,
		                                    aggregateValue, aggregateInverse, sqlite3_free);
		break;
	}
	if (rc == SQLITE_OK) {
		callsBack(c);
	}
	return rc;
}

SL_API int
sl_create_collation(int64_t db, const char *name, int32_t tag)
{
	int err = 0, rc;
	sl_conn *c = sl_conn_find(db, &err);
	sl_cb *cb;

	if (c == NULL) {
		return err;
	}
	if (name == NULL || tag < 0) {
		return SL_E_OPTION;
	}
	if (tag == 0) {
		return sqlite3_create_collation_v2(c->db, name, SQLITE_UTF8, NULL, NULL, NULL);
	}
	cb = sqlite3_malloc64(sizeof *cb);
	if (cb == NULL) {
		return SQLITE_NOMEM;
	}
	cb->c = c;
	cb->tag = tag;
	rc = sqlite3_create_collation_v2(c->db, name, SQLITE_UTF8, cb, collate, sqlite3_free);
	if (rc != SQLITE_OK) {
		sqlite3_free(cb);            /* unlike functions, a refused collation keeps no destructor call */
		return rc;
	}
	callsBack(c);
	return rc;
}

SL_API int
sl_set_authorizer(int64_t db, int32_t tag)
{
	int err = 0;
	sl_conn *c = sl_conn_find(db, &err);

	if (c == NULL) {
		return err;
	}
	if (tag < 0) {
		return SL_E_OPTION;
	}
	if (tag != c->authorizerTag) {
		c->authorizerTag = tag;
		/* set again: SQLite expires the statements prepared under the
		   other policy, which are authorized again at their next step */
		sqlite3_set_authorizer(c->db, sl_authorize, c);
	}
	if (tag != 0) {
		callsBack(c);
	}
	return 0;
}

SL_API int
sl_set_progress(int64_t db, uint32_t periodMs, int32_t tag)
{
	int err = 0;
	sl_conn *c = sl_conn_find(db, &err);

	if (c == NULL) {
		return err;
	}
	if (tag < 0 || (tag != 0 && (periodMs < 1 || periodMs > INT32_MAX))) {
		return SL_E_OPTION;
	}
	c->progressTag = tag;
	c->progressPeriodUs = tag != 0 ? (int64_t)periodMs * 1000 : 0;
	if (tag != 0) {
		callsBack(c);
	}
	return 0;
}

SL_API int
sl_calls_back(int64_t h)
{
	int64_t index = sl_slot_find_any(h);

	if (index < 0) {
		return 0;
	}
	if (sl_slots[index].kind == SL_KIND_CONNECTION) {
		return ((const sl_conn *)sl_slots[index].obj)->callsBack;
	}
	return sl_conn_of((uint32_t)index)->callsBack;
}
