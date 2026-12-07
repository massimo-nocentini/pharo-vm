/* cbk.h -- the callback kit, engine side (Phase 2 SPEC 4.2; docs in
 * plugins/CallbackKit/README.md).  No VM header: the library code of a
 * plugin (SQLite's functions and collations, PCRE2's callouts, the test
 * plugin's bodies) includes this file only.
 *
 * An operation (cbk_op) is one call of a library that may call back into
 * the image: a batch of SQLite rows, one PCRE2 match.  The glue of the
 * plugin (cbkGlue.h) starts it with a body, which runs on a C stack of its
 * own (the coroutine backend, the only one of v1: SPEC 4.1, DC-1).  When
 * the library needs the image, the body calls cbk_call, which makes the
 * request objects, switches back to the primitive, and the primitive
 * answers the operation object; the image evaluates the request in the
 * caller's Process and sends the same primitive again with the answer,
 * which switches back into the body: cbk_call then answers.  The image
 * side is the group CallbackKit of vm-plugins-primitives.st
 * (CallbackKitOperation>>run:, SPEC 4.3).
 *
 * The kit is compiled into each plugin that uses it (cmake/plugins.cmake,
 * pharo_add_callback_kit): its tables, its stacks and its counters are the
 * plugin's own, and its functions are hidden (CBK_INTERNAL).
 *
 * Threads: an operation runs on the thread that started it (the VM
 * thread); cbk_call from any other thread answers CBK_WRONG_THREAD without
 * touching the operation (R-K8). */
#ifndef CBK_H
#define CBK_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The kit's functions are compiled into every plugin that uses it, hidden,
 * so that no two copies interpose (the plugins' own entry points keep the
 * default visibility) */
#if defined(__GNUC__) && !defined(_WIN32)
# define CBK_INTERNAL __attribute__((visibility("hidden")))
#else
# define CBK_INTERNAL
#endif

/* Whether the target has a stack switch (the coroutine backend): the
 * hand-written switch on x86-64 System V and AArch64 (Linux, macOS),
 * Windows Fibers on Windows x64 and arm64.  Elsewhere (Emscripten, whose
 * WebAssembly cannot switch its call stack, 32-bit targets) the kit has no
 * backend and every operation is refused (CallbackKitUnavailable in the
 * image).  At run time a shadow stack (x86-64 CET, AArch64 GCS) or
 * PHARO_CBK_BACKEND=none turns the backend off too (DC-2, DC-3). */
#if defined(__EMSCRIPTEN__)
# define CBK_CORO_SUPPORTED 0
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__) || defined(_M_ARM64) || defined(__aarch64__))
# define CBK_CORO_SUPPORTED 1
#elif !defined(_WIN32) && (defined(__x86_64__) || defined(__aarch64__)) && (defined(__linux__) || defined(__APPLE__))
# define CBK_CORO_SUPPORTED 1
#else
# define CBK_CORO_SUPPORTED 0
#endif

/* The kinds of values that cross the kit (DC-12) */
typedef enum {
	CBK_NIL = 0,
	CBK_BOOL,	/* u.i: 0 or 1 */
	CBK_INT,	/* u.i: int64 -> SmallInteger, or a LargePositive/NegativeInteger */
	CBK_FLOAT,	/* u.d -> Float (SmallFloat64 or BoxedFloat64; NaN, infinities and -0.0 kept) */
	CBK_UTF8,	/* u.s: UTF-8 bytes -> ByteString when every code point is <= 0xFF,
			   else an instance of the class of the op's wideProto; each invalid
			   byte becomes U+FFFD */
	CBK_LATIN1,	/* u.s: bytes -> ByteString */
	CBK_UCS4,	/* u.s: n uint32 -> ByteString when every value is <= 0xFF, else the
			   wideProto's class; values above 0x10FFFF are kept (PCRE2's mode 2) */
	CBK_BYTES,	/* u.s: bytes -> ByteArray */
	CBK_INTS	/* u.s: n int64 -> Array of Integers (PCRE2's ovector) */
} cbk_kind;

#define CBK_KINDS 9
/* The bit of a kind in an accept set of cbk_call */
#define CBK_ACCEPT(kind) (1u << (kind))
#define CBK_ACCEPT_ANY ((1u << CBK_KINDS) - 1)

typedef struct {
	cbk_kind kind;
	union {
		int64_t i;
		double d;
		struct { const void *p; size_t n; } s;	/* n in units of the kind: bytes, uint32, int64 */
	} u;
} cbk_value;

/* One operation; opaque */
typedef struct cbk_op cbk_op;

/* The answers of cbk_call (SPEC 4.2) */
enum {
	CBK_OK = 0,		/* *answer holds the image's answer */
	CBK_ABORT = 1,		/* the operation is aborting (an error or a terminate in the
				   image, a close, a request the VM could not make): the
				   library must unwind, and every later call answers it too */
	CBK_NO_SERVER = 2,	/* reserved for a later re-entry backend */
	CBK_WRONG_THREAD = 3,	/* called from a thread other than the operation's */
	CBK_TOO_DEEP = 4,	/* CBK_MAX_OPS operations are live (an operation's start) */
	CBK_BAD_ANSWER = 5,	/* the answer was not of a kind the call accepts (the glue
				   refuses such an answer in the primitive instead: the image
				   signals CallbackKitBadAnswer, and the close aborts) */
	CBK_UNAVAILABLE = 6,	/* no backend */
	CBK_NO_MEMORY = 7	/* an operation's start: no C memory (handle, stack) */
};

/* The live operations of one copy of the kit at most (R-K9, DC-11) */
#define CBK_MAX_OPS 64
/* The arguments of one request at most */
#define CBK_MAX_ARGS 4096

/* Ask the image: evaluate the block registered under tag (an index of the
   image's registry, never an oop: R-K5) with the nargs values of args,
   and answer into *answer.  accept is a set of CBK_ACCEPT(kind): the kinds
   the caller can use.  Text and byte answers (UTF8, LATIN1, UCS4, BYTES,
   INTS) point into the operation's answer buffer, valid until the next
   cbk_call of op or its end.  Once a call answered anything but CBK_OK
   (except CBK_WRONG_THREAD), every later call of op answers CBK_ABORT at
   once.  The values of args (and the bytes they point to) are read before
   cbk_call answers.  Never call it while holding a pointer into object
   memory (R-K1). */
CBK_INTERNAL int cbk_call(cbk_op *op, int32_t tag, const cbk_value *args, int nargs,
                          uint32_t accept, cbk_value *answer);

/* 1 once op is aborting (a call answered CBK_ABORT or CBK_BAD_ANSWER, or
   the image closes op) */
CBK_INTERNAL int cbk_aborting(const cbk_op *op);
/* The callbacks of op answered so far: the glue's sinks re-read their
   destinations whenever it changed */
CBK_INTERNAL uint64_t cbk_epoch(const cbk_op *op);
/* The microseconds op spent in the image (from each switch out to the next
   resume), for deadlines that exclude it (DC-31); counted only while op is
   timed: from its start when its kind is, or from cbk_set_timed(op, 1),
   which a body calls when it has a deadline (two clock reads per callback:
   about 40 ns natively) */
CBK_INTERNAL int64_t cbk_image_us(const cbk_op *op);
CBK_INTERNAL void cbk_set_timed(cbk_op *op, int timed);
/* The plugin's state of op (the stateSize bytes the glue copied in) */
CBK_INTERNAL void *cbk_state(cbk_op *op);
/* The library handle op was started for (the glue's argument, R-K6, R-K7) */
CBK_INTERNAL uint64_t cbk_handle(const cbk_op *op);
/* Puts op in the LIFO group group (not 0): the operations of one group
   unwind innermost first.  primCallbackClose of an operation of a group
   while an operation of the same group opened after it is live (nested in
   one of its callbacks) fails with PrimErrInappropriate: that one must be
   closed first; so does a resend that would resume it then.  For a library whose nested calls on one handle must end
   in the reverse order of their starts: SQLite's statements of one
   connection (its statement journals; slCallback.c groups them by
   connection).  The operations of different groups, or of none, close in
   any order.  Kit stack or VM stack, before the operation's first
   callback. */
CBK_INTERNAL void cbk_set_lifo_group(cbk_op *op, uint64_t group);


/*** Bodies and kinds (the glue starts operations with them) ***/

/* A body runs the library call of an operation on the operation's stack
   and answers its result (the plugin's code; never a value of the kit) */
typedef int (*cbk_body)(cbk_op *op, void *state);

/* What the operations of one primitive have in common (static storage) */
typedef struct {
	const char *name;	/* "SQLite step", "PCRE2 scan": primCallbackInfo */
	size_t stackSize;	/* usable stack: SQLite 4 MiB, PCRE2 512 KiB, the test plugin
				   256 KiB (DC-9), below a guard page */
	size_t stateSize;	/* bytes of the plugin's per-op state (no oop, no pointer into
				   object memory in it: R-K1) */
	uint32_t destinations;	/* bit i set: argument i (0-based, the receiver not counted)
				   is a destination, kept in op.buffers (SPEC 5.2) */
	int timed;		/* keep cbk_image_us from the start (else cbk_set_timed) */
	/* The glue's check of the destinations of a live operation, on the VM's
	   stack before each resume (the image ran in between and may have
	   replaced or changed them): 1 when the objects of op.buffers (buffers,
	   an oop) are still what the primitive's first send accepted (classes,
	   mutability, sizes), given the plugin's state of op; else 0, and the
	   resend fails with PrimErrBadArgument without resuming.  NULL: the
	   kit's own check only (no forwarder, an object format).  It may use any
	   proxy call (it never runs on the kit's stack).  wideProto is the op's
	   wideProto slot, which the glue checked just before (an empty words
	   object, or nil): a destination identical to it needs no check of its
	   own.  It runs at every callback: keep it to the checks that a write
	   between two resumes needs (what is written only at the end, the glue
	   checks then). */
	int (*destinationsValid)(const void *state, int64_t buffers, int64_t wideProto);
	/* The end of an operation of this kind that the kit's resume primitive
	   finished (primCallbackResume: op answer:, SPEC 4.6): what the kind's
	   own primitive does once cbk_run answers CBK_RUN_DONE (its answers
	   written from cbk_finished(), cbk_release, the primitive's return or
	   failure), with the op at stack offset opIndex (1 there: the op is
	   the resume's first argument) and result the body's answer.  It
	   answers what a primitive answers (an sqInt).  VM stack.  NULL: the
	   operations of the kind are resumed by their own primitive only (the
	   resume fails PrimErrInappropriate). */
	int64_t (*finish)(int64_t opIndex, int result);
} cbk_kind_config;

#ifdef __cplusplus
}
#endif
#endif
