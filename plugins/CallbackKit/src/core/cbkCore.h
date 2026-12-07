/* cbkCore.h -- the private interface of the kit's core (cbkCore.c): the
 * table of operations, their packed ids, the request numbering, the answer
 * buffer, the clock and the thread check.  No VM header.  Included by the
 * glue (src/glue/cbkGlue.c) and the C tests (tests/kittest.c), never by a
 * plugin's own code, which uses cbk.h and cbkGlue.h.
 *
 * An operation's life: cbk_core_open (FRESH: an id, a stack, the state
 * copied), cbk_core_resume (RUNNING on its stack until the body calls
 * cbk_call, PENDING, or returns, FINISHED), cbk_core_answer +
 * cbk_core_resume for each request, cbk_core_free once FINISHED, or
 * cbk_core_close in any state (aborts until the body returns).  Nothing
 * here is thread-safe: the VM thread drives every operation of a copy. */
#ifndef CBK_CORE_H
#define CBK_CORE_H
#include "cbk.h"

/* The backends (SPEC 4.1: the coroutine only in v1) */
enum { CBK_BACKEND_NONE = 0, CBK_BACKEND_COROUTINE = 1 };

/* cbk_core_resume's answers */
enum { CBK_CORE_PENDING = 1, CBK_CORE_DONE = 2 };

/* Stacks kept for the next operations when one ends (DC-9) */
#define CBK_STACK_CACHE 2

/* The packed ids of SPEC 5.3: (1 << 56) | nonce16 << 40 | generation20 << 20
   | index20, the nonce drawn at each cbk_core_setup */
#define CBK_ID_TAG ((uint64_t)1 << 56)

/* Sets the copy up: draws the nonce of the ids from seed, and picks the
   backend: the coroutine where CBK_CORO_SUPPORTED and the process has no
   shadow stack, else none; override "none" turns it off, "coroutine"
   keeps the choice, anything else is ignored (DC-3).  Answers the backend.
   May be called again (a simulated reload in the tests): live operations
   are kept, but their ids no longer resolve. */
CBK_INTERNAL int cbk_core_setup(uint64_t seed, const char *override);
CBK_INTERNAL int cbk_core_backend(void);
/* "coroutine" or "none" (static storage) */
CBK_INTERNAL const char *cbk_core_backend_name(void);
/* The switch: "asm-x86_64-sysv", "asm-aarch64", "fibers", or "none" */
CBK_INTERNAL const char *cbk_core_switch_name(void);

/* Called by cbk_call on the operation's stack, after the request is
   numbered and before the switch: makes the request's objects (the glue).
   Answers 0; a positive primitive failure code (the operation aborts and
   its primitive fails with that code); or a negative one, -code, when the
   request may be made later (no room in object memory now): the operation
   switches back all the same with its request undelivered
   (cbk_core_undelivered), and the glue makes it again on the VM's stack
   when the image sends the primitive again. */
typedef int (*cbk_request_hook)(cbk_op *op);
CBK_INTERNAL void cbk_core_set_request_hook(cbk_request_hook hook);

/* A new operation of kind k for handle running body on state (stateSize
   bytes copied), FRESH; NULL with *status CBK_UNAVAILABLE (no backend),
   CBK_TOO_DEEP (CBK_MAX_OPS live) or CBK_NO_MEMORY */
CBK_INTERNAL cbk_op *cbk_core_open(const cbk_kind_config *k, uint64_t handle, cbk_body body,
                                   const void *state, int *status);
/* The live operation of id, or NULL (never opened, freed, or of another
   setup) */
CBK_INTERNAL cbk_op *cbk_core_lookup(int64_t id);
CBK_INTERNAL int64_t cbk_core_id(const cbk_op *op);
CBK_INTERNAL const cbk_kind_config *cbk_core_kind(const cbk_op *op);

/* Runs op (FRESH or PENDING with its answer given) until its body asks the
   image (CBK_CORE_PENDING) or returns (CBK_CORE_DONE); a FINISHED op
   answers CBK_CORE_DONE at once */
CBK_INTERNAL int cbk_core_resume(cbk_op *op);
/* 1 while a request of op waits for its answer */
CBK_INTERNAL int cbk_core_pending(const cbk_op *op);
/* The resume's checks in one call: 1 when op is of kind k and handle and a
   request of it is pending, with *seq its number, *accept its kinds and
   *undelivered its undelivered code (cbk_core_undelivered); else 0 */
CBK_INTERNAL int cbk_core_pending_request(const cbk_op *op, const cbk_kind_config *k, uint64_t handle,
                                          uint64_t *seq, uint32_t *accept, int *undelivered);
CBK_INTERNAL int cbk_core_finished(const cbk_op *op);
/* The number of op's pending (or last) request; numbers count up across
   every operation of the copy and are never 0 (DC-34) */
CBK_INTERNAL uint64_t cbk_core_seq(const cbk_op *op);
/* The pending request: its tag, its values and the kinds it accepts */
CBK_INTERNAL int32_t cbk_core_request(const cbk_op *op, const cbk_value **args, int *nargs, uint32_t *accept);
/* A buffer of at least bytes for the answer of op's pending request (the
   glue converts text into it), or NULL */
CBK_INTERNAL void *cbk_core_answer_buffer(cbk_op *op, size_t bytes);
/* The answer to op's pending request: status CBK_OK with *answer (bytes
   copied into the answer buffer unless they are in it already),
   CBK_BAD_ANSWER or CBK_ABORT (answer ignored).  Answers 0, or
   CBK_NO_MEMORY (the bytes could not be copied: nothing changed). */
CBK_INTERNAL int cbk_core_answer(cbk_op *op, int status, const cbk_value *answer);
/* The failure code of op's pending request when its objects are not made
   yet (0 when they are), and its clearing once the glue made them */
CBK_INTERNAL int cbk_core_undelivered(const cbk_op *op);
CBK_INTERNAL void cbk_core_delivered(cbk_op *op);
/* Makes op abort: its pending call (and every later one) answers
   CBK_ABORT; failCode, when not 0, is the primitive failure the glue
   reports at the end */
CBK_INTERNAL void cbk_core_abort(cbk_op *op, int failCode);
CBK_INTERNAL int cbk_core_fail_code(const cbk_op *op);
/* The bytes of object memory that op's failure PrimErrNoMemory needs (the
   most of those given; 0 when unknown) */
CBK_INTERNAL void cbk_core_need_bytes(cbk_op *op, size_t bytes);
CBK_INTERNAL size_t cbk_core_needed_bytes(const cbk_op *op);
/* The body's answer, once FINISHED */
CBK_INTERNAL int cbk_core_result(const cbk_op *op);
/* Frees a FINISHED or FRESH op (a FRESH one's body never runs) */
CBK_INTERNAL void cbk_core_free(cbk_op *op);
/* Aborts op until its body returns (each pending call answers CBK_ABORT),
   frees it and answers its body's result (0 for a FRESH op, whose body
   never ran) */
CBK_INTERNAL int cbk_core_close(cbk_op *op);

/* 1 when op belongs to a LIFO group (cbk_set_lifo_group) in which an
   operation opened after op is live: op can be neither closed nor resumed
   before it ends */
CBK_INTERNAL int cbk_core_lifo_blocked(const cbk_op *op);

/* The live operations; whether one of them was started for handle */
CBK_INTERNAL int cbk_core_live(void);
CBK_INTERNAL int cbk_core_handle_busy(uint64_t handle);
/* Callbacks answered and operations aborted, in this copy */
CBK_INTERNAL void cbk_core_stats(uint64_t *calls, uint64_t *aborts);
/* Refuses (0) while an operation is live, whose stack runs this copy's
   code; else frees the cached stacks and answers 1 (unload, SPEC 4.2) */
CBK_INTERNAL int cbk_core_shutdown(void);

/* The operation whose stack runs now (its body, the library, a sink), or
   NULL on the VM's own stack */
CBK_INTERNAL cbk_op *cbk_core_running(void);
/* Whether the calling code runs on the stack of an operation of this copy
   (the address of a local variable inside the running op's stack) */
CBK_INTERNAL int cbk_core_on_kit_stack(void);
/* The bytes of op's stack ever written (0 when not seen: fibers), and the
   most of every stack this copy holds; for the tests */
CBK_INTERNAL size_t cbk_core_stack_used(const cbk_op *op);
CBK_INTERNAL size_t cbk_core_stack_high_water(void);
/* A monotonic clock in microseconds */
CBK_INTERNAL int64_t cbk_core_now_us(void);

#endif
