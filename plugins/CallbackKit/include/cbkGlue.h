/* cbkGlue.h -- the callback kit, glue side (Phase 2 SPEC 4.2): what a
 * plugin's primitives call to start and resume operations, to convert
 * values, and the kit's two primitives.  Includes the VM's headers; the
 * plugin includes it after sqConfig.h, virtualMachine.h and
 * sqPlatformSpecific.h.
 *
 * The operation object (the image's CallbackKitOperation, SPEC 4.3, DC-8)
 * has these slots, read and written by index; the glue checks at every
 * use that it is a pointers object with at least CBK_OP_SLOTS slots:
 *
 *   0 id           0 for a fresh op, else the packed id of a live (or a
 *                  closed, now dead) operation
 *   1 primitives   the plugin's primitives class (the image's; never read)
 *   2 buffers      the destinations of the batch (an Array made by the glue)
 *   3 requestTag   the registry index of the block to evaluate
 *   4 requestArgs  the Array of the request's values
 *   5 requestSeq   the request's number
 *   6 answer       the block's answer (the image's)
 *   7 answerSeq    the number of the request answered (the image's)
 *   8 wideProto    an empty instance of the class of wide text (WideString
 *                  new), or nil (then wide text arrives as a ByteArray of
 *                  UTF-8 bytes, or of UCS-4 units)
 *   9 registry     (the image's; never read)
 *  10 session      (the image's; never read)
 *
 * A callback-capable primitive takes the op as one argument (DC-7: the
 * last one; nil means "no kit") and, after its own checks, calls cbk_run:
 *
 *     sqInt rc = cbk_run(&kind, 0, handle, body, &state, &result);
 *     if (rc == CBK_RUN_FAILED) return 0;              (the failure is set)
 *     if (rc == CBK_RUN_PENDING) return cbk_return_pending(0);
 *     ... CBK_RUN_DONE: write the answers, reading the destinations with
 *         cbk_destination(cbk_finished(), i) and the state with
 *         cbk_state(cbk_finished()) ...
 *     cbk_release();
 *     return the answer;
 *
 * Proxy calls on a kit stack (R-K2): the body, the library and its sinks
 * run on the operation's stack, inside the primitive invocation that
 * resumed it.  There they may call only functions that run no Smalltalk,
 * collect nothing and switch no process: instantiateClassindexableSize
 * (it schedules a scavenge but never runs one, and goes to old space when
 * eden is full), storePointerofObjectwithValue, fetchPointerofObject,
 * slotSizeOf, byteSizeOf, firstIndexableField, fetchClassOf, isPointers,
 * isBytes, isWords, isIntegerObject, integerObjectOf, integerValueOf,
 * floatObjectOf of a value a SmallFloat64 holds (no allocation), the
 * constants (nilObject, trueObject, falseObject, class*), failed, and
 * primitiveFailFor (a sink clears the code a refused allocation set, so
 * that the operation's own answer, e.g. SQLite's NEED_GC, survives).
 * Never stackValue (destinations come from op.buffers: R-K1),
 * methodReturn..., pop... and push..., signalSemaphoreWithIndex, nor the eden-only
 * allocators (signed64BitIntegerFor, floatObjectOf of a boxed value,
 * clone...: they abort the VM when eden's reserve is spent).  The code that
 * runs there is marked by CBK_KIT_STACK_BEGIN / CBK_KIT_STACK_END comments,
 * which the rules lane of tests/run-c-tests.sh checks, with the functions
 * of the same file that the marked code calls (transitively); the C tests' fake
 * VM refuses any other function called on a kit stack. */
#ifndef CBK_GLUE_H
#define CBK_GLUE_H
#include "cbk.h"

/* The slots of a CallbackKitOperation (0-based) and its layout version */
enum {
	CBK_OP_ID = 0, CBK_OP_PRIMITIVES, CBK_OP_BUFFERS, CBK_OP_REQUEST_TAG, CBK_OP_REQUEST_ARGS,
	CBK_OP_REQUEST_SEQ, CBK_OP_ANSWER, CBK_OP_ANSWER_SEQ, CBK_OP_WIDE_PROTO, CBK_OP_REGISTRY,
	CBK_OP_SESSION, CBK_OP_SLOTS
};
#define CBK_OP_LAYOUT_VERSION 1

/* Primitive failure codes the VM's headers may not name (the image's
   primitive error table: 15 #'resource limit exceeded', 20 #'callback
   error') */
#ifndef PrimErrLimitExceeded
# define PrimErrLimitExceeded 15
#endif
#ifndef PrimErrCallbackError
# define PrimErrCallbackError 20
#endif

/* cbk_run's answers */
enum { CBK_RUN_FAILED = -1, CBK_RUN_DONE = 0, CBK_RUN_PENDING = 1 };

/* From setInterpreter: records the proxy, draws the nonce of the ids (from
   the clocks, the session and addresses) and picks the backend (the
   coroutine where the switch exists and no shadow stack is active;
   PHARO_CBK_BACKEND=none turns it off, DC-3).  Checks no class (none is
   known then: the op layout is checked at every use).  Windows: the VM
   thread becomes a fiber at the first operation, unless it is one
   already.  Answers 1: the plugin loads without a backend too (its
   operations then fail with PrimErrUnsupported). */
CBK_INTERNAL int cbk_init(struct VirtualMachine *vm);
/* The kinds of the plugin, for its primCallbackInfo (static storage; up
   to 8).  Kept in the plugin's own translation unit (the static variables
   below, one copy per file that includes this header), not in the kit:
   the builtin plugins of a VM (Emscripten) link one copy of the kit, whose
   statics they share */
static const cbk_kind_config *const *cbk_plugin_kinds;
static int cbk_plugin_kind_count;
static inline void
cbk_declare_kinds(const cbk_kind_config *const *kinds, int count)
{
	cbk_plugin_kinds = kinds;
	cbk_plugin_kind_count = count;
}
/* From shutdownModule: 0 while an operation of this plugin is live (its
   stack runs the plugin's code: the VM keeps the module), else frees the
   cached stacks and answers 1 */
CBK_INTERNAL int cbk_shutdown(void);
/* CBK_BACKEND_NONE (0) or CBK_BACKEND_COROUTINE (1) */
CBK_INTERNAL int cbk_backend(void);

/* In a callback-capable primitive, after its own checks.  opIndex is the
   stack offset of the op argument (0 when it is the last), handle the
   library handle of the call (R-K6, R-K7).
   - A fresh op (id 0): checks wideProto, opens an operation (the state
     copied), makes op.buffers from the kind's destination arguments, sets
     the op's id and zeroes its sequence slots, and runs body on the
     operation's stack.
   - A live op: checks that it is of kind k and handle, that a request is
     pending and that answerSeq is its number, converts the answer to a
     kind the request accepts, and resumes the body.
   Answers CBK_RUN_PENDING (the request is in the op: answer
   cbk_return_pending), CBK_RUN_DONE (*result is the body's answer;
   cbk_finished() is the operation until cbk_release()), or CBK_RUN_FAILED
   with the primitive's failure set: PrimErrUnsupported (no backend),
   PrimErrBadArgument (not an op, a bad wideProto, or destinations of a
   live op that the kind's destinationsValid refuses), PrimErrNotFound (an
   id of a closed operation or of an earlier session), PrimErrInappropriate
   (an op of another kind or handle, no request pending, or a mismatched
   answer number), PrimErrCallbackError (an answer the request does not
   accept: the op stays pending, and its close aborts it),
   PrimErrLimitExceeded (CBK_MAX_OPS operations live), PrimErrNoCMemory.
   When op.buffers could not be allocated for a fresh op, or a sink of the
   body found no room (cbk_abort_no_room), it answers CBK_RUN_PENDING with
   the op made fresh again and requestArgs the bytes needed (never a
   PrimErrNoMemory failure: cbk_abort_no_room).
   A request whose objects could not be made (instantiateClassindexableSize
   neither collects nor grows memory) is CBK_RUN_PENDING too, with the op's
   requestArgs the SmallInteger of the bytes the request needs and
   requestSeq unchanged: the image collects, grows memory by that much if
   the collection did not free it, and sends the primitive again, which
   makes the request on the VM's stack. */
CBK_INTERNAL sqInt cbk_run(const cbk_kind_config *k, sqInt opIndex, uint64_t handle, cbk_body body,
                           const void *state, int *result);
/* The id of an op object: 0 for a fresh one, or for an object that is no
   op (a primitive's cheap test of a resend, e.g. to skip work the kit
   ignores then; cbk_run checks the op again).  VM stack. */
CBK_INTERNAL int64_t cbk_op_id(sqInt op);
/* methodReturnValue of the op object (at opIndex) */
CBK_INTERNAL sqInt cbk_return_pending(sqInt opIndex);
/* The operation that just finished (CBK_RUN_DONE), until cbk_release */
CBK_INTERNAL cbk_op *cbk_finished(void);
/* Frees the finished operation and resets the op object (id 0, buffers and
   requestArgs nil): it may start another operation */
CBK_INTERNAL void cbk_release(void);
/* Frees the finished operation, whose destinations the primitive refuses at
   its end, and drops the op object's buffers and requestArgs but keeps its
   id, which names no live operation any more: the primitive's failure then
   reaches the image as one of the kit's (the op had an id), as a refusal
   before a resume does, and the op's close answers nil */
CBK_INTERNAL void cbk_release_refused(void);

/* The i-th destination of op (its op.buffers slot), re-read at every call
   (R-K1): on op's stack, or on the VM stack during the primitive that
   resumed or finished it; nil when there is none.  Kit stack: allowed. */
CBK_INTERNAL sqInt cbk_destination(cbk_op *op, int i);
/* Makes op abort (its next cbk_call, and every later one, answers
   CBK_ABORT) and its primitive fail with failCode at the end.  Kit stack:
   allowed. */
CBK_INTERNAL void cbk_abort(cbk_op *op, sqInt failCode);
/* A sink whose object could not be made: op aborts, and at its end the
   primitive answers the op made fresh again with requestArgs bytes (at
   least CBK_NO_ROOM_BYTES), as cbk_return_no_room; the image's run:
   collects, grows memory and sends the primitive again, which runs the
   operation afresh.  cbk_abort(op, PrimErrNoMemory), or a failure
   PrimErrNoMemory the body leaves, does the same with
   CBK_NO_ROOM_BYTES.  The kit never fails a primitive with
   PrimErrNoMemory: the VM's retry of such a failure (a scavenge, then a
   full GC) ends in CoInterpreter>>ceActivateFailingPrimitiveMethod:, which
   reads the method's header through a pointer the full GC does not
   update.  Kit stack: allowed. */
CBK_INTERNAL void cbk_abort_no_room(cbk_op *op, size_t bytes);
#define CBK_NO_ROOM_BYTES ((size_t)1 << 20)
/* In a callback-capable primitive, instead of failing with PrimErrNoMemory
   for an operation that finished (cbk_release done) or never started:
   answers the op at opIndex made fresh again, with requestArgs bytes (at
   least CBK_NO_ROOM_BYTES) and its sequence numbers 0, so that the image
   makes room and sends the primitive again.  VM stack. */
CBK_INTERNAL sqInt cbk_return_no_room(sqInt opIndex, size_t bytes);

/* A new object of the value (cbk_kind of cbk.h), or 0 when an allocation
   failed; wide text takes the class of the current op's wideProto.  Kit
   stack: allowed (it allocates with instantiateClassindexableSize only). */
CBK_INTERNAL sqInt cbk_object_of(const cbk_value *v);
/* The C value of an object, as an answer accepting accept: 1, or 0 when
   the object is of no accepted kind (a bad answer).  Text and bytes are
   converted into op's answer buffer (op may be NULL: then they point into
   the object, valid until the primitive returns).  VM stack only. */
CBK_INTERNAL int cbk_value_of(cbk_op *op, sqInt oop, uint32_t accept, cbk_value *v);

/* The bytes of op's stack ever written (its high-water mark; 0 where it
   cannot be seen: Windows fibers), and the usable size of op's stack */
CBK_INTERNAL size_t cbk_stack_bytes_used(cbk_op *op);
CBK_INTERNAL size_t cbk_stack_size(cbk_op *op);

/* Whether a live operation of this plugin was started for handle (R-K6:
   close, reset, finalize and release of that handle are refused) */
CBK_INTERNAL int cbk_handle_busy(uint64_t handle);

/* The kit's two primitives (SPEC 4.2); CBK_PRIMITIVES defines them in the
   plugin, whose exports table lists them with accessor depth 0:
     primCallbackClose: anOp   resumes a live op with aborts until its body
                               returns, frees it; answers the body's result
                               (an Integer), or nil when the op is not live
                               (idempotent).  The op keeps its now dead id:
                               a later send of a primitive with it fails
                               PrimErrNotFound.  Fails PrimErrInappropriate,
                               closing nothing, when an op of the same LIFO
                               group opened after it is live
                               (cbk_set_lifo_group).
     primCallbackInfo          {backend name. live ops. max live ops.
                               callbacks answered. operations aborted.
                               {{kind name. stack size}...}. op layout
                               version. switch name} */
CBK_INTERNAL sqInt cbk_primitive_close(void);
/* primCallbackInfo with the kinds of the calling plugin (cbk_declare_kinds
   in its file) */
CBK_INTERNAL sqInt cbk_primitive_info(const cbk_kind_config *const *kinds, int count);
/* The kit's lighter resume (SPEC 4.6), the third primitive of
   CBK_PRIMITIVES:
     primCallbackResume: anOp answer: anObject
   the answer of anOp's pending request, given to the library without the
   resend of the kind's own primitive (whose arguments are checked, then
   ignored, at a resume: the destinations live in op.buffers).  Legal for an
   op whose kind is one of the plugin's (cbk_declare_kinds) and has a
   finish; the first send of an operation is always its own primitive.
   Every check of a resume by cbk_run is made (the LIFO group, the
   wideProto, the answer's number against the pending request's, the
   destinations of op.buffers by the kind's destinationsValid, the
   answer's kind), and a request not made for want of room is made here as
   there (anObject is then ignored).  Answers anOp while a request is
   pending, else what the kind's finish answers (the result of the kind's
   primitive).  Fails as cbk_run for a live op, and PrimErrInappropriate for
   a fresh op (id 0: nothing to resume), an op of a kind of another plugin
   or without a finish, PrimErrBadNumArgs.  Accessor depth 2 (op, its
   slots, the slots of op.buffers), as the kinds' primitives. */
CBK_INTERNAL sqInt cbk_primitive_resume(const cbk_kind_config *const *kinds, int count);

#define CBK_PRIMITIVES \
	EXPORT(sqInt) primitiveCallbackClose(void) { return cbk_primitive_close(); } \
	EXPORT(sqInt) primitiveCallbackInfo(void) { return cbk_primitive_info(cbk_plugin_kinds, cbk_plugin_kind_count); } \
	EXPORT(sqInt) primitiveCallbackResume(void) { return cbk_primitive_resume(cbk_plugin_kinds, cbk_plugin_kind_count); }

#endif
