/* asyncJobs.h -- asynchronous jobs for plugins (VM core, libPharoVMCore).
 *
 * A plugin describes long native work as a step function over a state it
 * owns.  Natively the core runs the steps on a pool thread; on WebAssembly
 * (and with threads: 0) a slice runner on the VM thread runs them.  On
 * completion the core appends {clientKey, state, value} to a completion ring
 * and signals the ONE external semaphore the image registered for the pool.
 * It signals when the ring goes from empty to non-empty, so the image drains
 * it until async_next_finished answers 0 before it waits again: a record
 * appended after that drain signals, one appended before it is drained.
 * src/common/sqAsyncJobs.c is the implementation; tests/async its tests.
 *
 * The contract of a step function (the plugin author's):
 *  1. Do bounded work, then return: about 1 MiB of input natively, 256 KiB
 *     on WebAssembly.  On a pool thread the core calls the steps again until
 *     DONE, a negative answer or a cancel (deadlineNs is INT64_MAX there:
 *     the steps exist for the latency of a cancel); in the slice runner it
 *     starts no step after deadlineNs, which a step may also check.
 *  2. Never block on the image, wait for another job, or call async_submit,
 *     async_discard or the interpreterProxy: touch only the C memory the
 *     state owns.  The VM-thread-only functions refuse other threads.
 *  3. Read everything needed before answering: once a step answers DONE, a
 *     negative code, or MORE after a cancel, the VM thread may release the
 *     state at any time.
 *  4. Cancel cooperatively: poll async_cancelled(ctx) in long loops.
 *  5. release runs on the VM thread, never during a step of the job, under
 *     the core's lock: it frees plain memory only and calls no async_*.
 *  6. A library thread pool created on the VM thread is created inside
 *     async_call_masked, so that its threads do not take the image's
 *     asynchronous signals.
 * The value of a finished job: its last progress count when DONE, the
 * step's negative code when FAILED, 0 when CANCELLED by async_cancel or
 * async_discard, ASYNC_E_CLOSING when cancelled by async_owner_shutdown,
 * and ASYNC_E_NORUNNER when FAILED because fork() lost its thread.
 *
 * The functions are exported by libPharoVMCore (dllexport on Windows) and
 * versioned by async_protocol(), not by the interpreterProxy: a plugin that
 * calls them does not load on a VM without them (RTLD_NOW), and the image
 * reports the plugin unavailable.
 *
 * This header defines its own export macro instead of including
 * exportDefinition.h, which #undefs EXPORT: a builtin plugin
 * (SQUEAK_BUILTIN_PLUGIN) redefines EXPORT as static, and must still be able
 * to include this header after doing so.
 */
#ifndef PHARO_ASYNC_JOBS_H
#define PHARO_ASYNC_JOBS_H

#include <stdint.h>

#ifdef _WIN32
# define ASYNC_API(returnType) __declspec(dllexport) returnType
#else
# define ASYNC_API(returnType) returnType
#endif

#define ASYNC_PROTOCOL 1

/* a step's answer; any negative value is the plugin's error code, kept as the job's value */
#define ASYNC_STEP_DONE 0
#define ASYNC_STEP_MORE 1

/* job states, as the image sees them */
enum { ASYNC_QUEUED = 0, ASYNC_RUNNING = 1, ASYNC_DONE = 2, ASYNC_FAILED = 3, ASYNC_CANCELLED = 4 };

/* async_submit's failures (ids are positive) */
#define ASYNC_E_LIMIT    (-1)   /* ASYNC_MAX_JOBS jobs exist (finished but not discarded included) */
#define ASYNC_E_NOMEM    (-2)
#define ASYNC_E_NORUNNER (-3)   /* no thread could be started (native, threads > 0); also the value of a job a fork lost */
#define ASYNC_E_CLOSING  (-4)   /* the owner is being shut down; also the value of the jobs it cancelled */
#define ASYNC_E_THREAD   (-5)   /* a VM-thread-only function called on another thread (a debug build aborts) */
#define ASYNC_E_ARGUMENT (-6)   /* no owner, no kind or no step function */
#define ASYNC_MAX_JOBS   65536
#define ASYNC_MAX_THREADS 64

typedef struct AsyncStepContext {
	int64_t deadlineNs;         /* async_now_ns() after which the step should answer MORE; INT64_MAX on a pool thread */
	const volatile int *cancel; /* non-zero once cancel was asked: answer soon, with any answer */
	volatile int64_t *progress; /* the step may store a growing count here (e.g. input bytes consumed) */
	int worker;                 /* 0..n-1 on a pool thread, -1 in the slice runner */
} AsyncStepContext;

typedef struct AsyncJobKind {
	const char *name;                                       /* "zstd.compress": statistics and debugging */
	int  (*step)(void *state, const AsyncStepContext *ctx); /* off the VM thread natively: no interpreterProxy, no oop */
	void (*release)(void *state);                           /* on the VM thread: frees the state; never concurrent with step;
	                                                           plain memory only, and no async_* call; may be NULL */
} AsyncJobKind;

typedef struct AsyncOwner AsyncOwner;   /* one per plugin load */

/* A step reads the cancel flag and stores its progress through these: the
 * VM thread writes the one and reads the other at the same time, so plain
 * accesses would be data races (ThreadSanitizer reports them). */
static inline int
async_cancelled(const AsyncStepContext *ctx)
{
	return __atomic_load_n(ctx->cancel, __ATOMIC_RELAXED) != 0;
}

static inline void
async_set_progress(const AsyncStepContext *ctx, int64_t count)
{
	__atomic_store_n(ctx->progress, count, __ATOMIC_RELAXED);
}

/* any thread */
ASYNC_API(int)     async_protocol(void);                         /* ASYNC_PROTOCOL */

/* VM thread only, unless marked */
ASYNC_API(AsyncOwner *) async_owner_new(const char *moduleName); /* NULL without memory; records the VM thread */
ASYNC_API(void)    async_owner_shutdown(AsyncOwner *owner);      /* cancel all its jobs, wait until none of its steps runs,
                                                                    release all; the owner is freed */
ASYNC_API(int64_t) async_submit(AsyncOwner *owner, const AsyncJobKind *kind, void *state,
                                int64_t clientKey, int64_t lane); /* id > 0, or ASYNC_E_*; lane 0 = none;
                                                                    on a failure the state stays the caller's */
ASYNC_API(int)     async_state(int64_t id, int64_t *value, int64_t *progress); /* a state, or -1 if not found */
ASYNC_API(int)     async_cancel(int64_t id);                     /* 1 asked, 0 already finished, -1 not found */
ASYNC_API(void *)  async_finished_state(AsyncOwner *owner, int64_t id, int *state, int64_t *value);
                                                                 /* the plugin's state of a finished job of this owner, else NULL */
ASYNC_API(int)     async_discard(int64_t id);                    /* release now if finished, else cancel and release when the
                                                                    step returns; 1, or -1 not found */
ASYNC_API(int)     async_next_finished(int64_t *triples, int max); /* {clientKey, state, value} x n; answers n (0: empty) */
ASYNC_API(int)     async_configure(int threads, int64_t semaphoreIndex); /* -1 leaves a value unchanged; answers the
                                                                    threads, or -1 for a bad value */
ASYNC_API(int)     async_info(int64_t *slots, int n);            /* the ASYNC_INFO_* slots below; answers how many */
ASYNC_API(int)     async_run_slice(int64_t budgetNs);            /* runs steps on the calling thread; answers the jobs left runnable */
ASYNC_API(int)     async_pending(void);                          /* any thread: runnable jobs exist (cheap, atomic) */
ASYNC_API(int64_t) async_now_ns(void);                           /* any thread: the monotonic clock of deadlines */
ASYNC_API(void)    async_call_masked(void (*fn)(void *), void *arg); /* any thread: fn with async signals blocked
                                                                    (threads it creates inherit the mask) */

/* async_info's slots, 0-based */
enum {
	ASYNC_INFO_PROTOCOL = 0, ASYNC_INFO_MODE, ASYNC_INFO_THREADS, ASYNC_INFO_MAX_THREADS, ASYNC_INFO_CPUS,
	ASYNC_INFO_QUEUED, ASYNC_INFO_RUNNING, ASYNC_INFO_FINISHED, ASYNC_INFO_SUBMITTED, ASYNC_INFO_COMPLETED,
	ASYNC_INFO_RING_HIGH_WATER, ASYNC_INFO_SEMAPHORE, ASYNC_INFO_SLOTS
};

/* async_info's modes */
enum { ASYNC_MODE_THREADS = 1, ASYNC_MODE_SLICES = 2, ASYNC_MODE_WASM = 3 };

#endif /* PHARO_ASYNC_JOBS_H */
