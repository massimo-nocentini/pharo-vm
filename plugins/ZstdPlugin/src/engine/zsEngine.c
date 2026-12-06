/* zsEngine.c -- the engine of the ZstdPlugin: zstd 1.6.0 behind the calls of
 * include/common/zsEngine.h (which says what each does), the streams' step
 * functions on the asynchronous jobs of the VM core, and zstd's own thread
 * pool.  No VM header: the glue (src/common/ZstdPlugin.c) talks to the VM.
 *
 * Threads.  The VM thread calls the zs_* functions and runs the releases of
 * the jobs; the steps of a stream's jobs run one at a time (their lane), on
 * a pool thread or in the slice runner.  What both sides touch:
 *  - a stream's published chunks and its count of untaken bytes: under
 *    `lock' (a pthread mutex natively; nothing on Emscripten, which has one
 *    thread).  No async_* function is called while `lock' is held, so the
 *    order is always the core's lock, then this one (a release runs under
 *    the core's lock and may take this one);
 *  - a stream's failure code and the count of held bytes: atomics;
 *  - everything else of a stream (its zstd context, the chunk being filled,
 *    the counts of the steps) belongs to the steps of its lane, then to its
 *    close job, then to that job's release, in that order; the VM thread
 *    reads none of it while the stream lives.
 *
 * Memory.  Each job owns its copy of its input, freed by its release; the
 * close step frees the stream's zstd context and its output chunks on the
 * pool thread (the lane runs it after every earlier step, and the handle is
 * gone, so nothing else touches them), and the release of the close job
 * frees the rest of the stream.  A close that could not be submitted (no
 * memory, ASYNC_MAX_JOBS jobs) leaves its stream to the orphans, whose close
 * is submitted again at the next call that sweeps (sweepCloses); a close
 * job cancelled before its step ran (only async_owner_shutdown does that:
 * the plugin is being unloaded) also leaves its stream to the orphans, which
 * zs_shutdown frees.  `held' counts the inputs not yet released, the
 * capacity of every output chunk not yet taken, and the size of each
 * stream's zstd context as of its last step (ZSTD_sizeof_CCtx/DCtx: its
 * window and tables, which zstd allocates in the steps; for a compressor
 * with zstd workers, zstd's estimate, reserved when the stream is made); a
 * step that would take it past the budget fails with ZS_E_BUDGET, a submit
 * or the making of such a compressor with ZS_E_BUDGET.  A step that fails
 * frees its stream's context at once (the stream is broken, no step of it
 * runs again), so that a broken stream holds only its output until it is
 * freed.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ZSTD_STATIC_LINKING_ONLY	/* ZSTD_threadPool, ZSTD_findDecompressedSize */
#include "zstd.h"
#include "zstd_errors.h"

#include "zsEngine.h"

#ifdef __EMSCRIPTEN__
# define ZS_THREADS 0
#else
# define ZS_THREADS 1
# include <pthread.h>
#endif

#if ZS_THREADS
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
# define LOCK() pthread_mutex_lock(&lock)
# define UNLOCK() pthread_mutex_unlock(&lock)
#else
# define LOCK() ((void)0)
# define UNLOCK() ((void)0)
#endif

#define LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define ADD(p, v) __atomic_add_fetch((p), (v), __ATOMIC_ACQ_REL)

#define ID_TAG ((int64_t)1 << 56)
#define INDEX_BITS 20
#define INDEX_MASK (((int64_t)1 << INDEX_BITS) - 1)
#define GENERATION_MASK (((int64_t)1 << 20) - 1)

/* An output chunk: published (in the stream's list) or being filled */
typedef struct ZsChunk {
	struct ZsChunk *next;
	size_t capacity;	/* counted in held */
	size_t size;		/* written */
	size_t taken;		/* copied out by zs_stream_take */
	unsigned char data[];
} ZsChunk;

/* A job of a stream as the VM thread knows it: its id and its place in the
 * stream's order */
typedef struct ZsJobRef {
	int64_t id;
	uint64_t seq;
} ZsJobRef;

typedef struct ZsStream {
	int64_t handle;
	int decompressor;
	ZSTD_CCtx *cctx;
	ZSTD_DCtx *dctx;
	int64_t maxOutput;	/* a decompressor's cap */
	size_t unit;		/* input per step (compressor), output per step (decompressor) */
	/* the steps' (one at a time) */
	ZsChunk *filling;
	uint64_t doneSeq;	/* the jobs that ended well, in order (atomic: trimJobs reads it on the VM thread) */
	int64_t produced;	/* output bytes made */
	size_t frameLeft;	/* a decompressor's last answer of ZSTD_decompressStream: 0 at the end of a frame */
	int64_t contextHeld;	/* the size of the zstd context counted in held */
	int64_t contextEstimate;	/* a compressor with zstd workers: the size counted for its context */
	/* the VM thread's */
	uint64_t submittedSeq;
	int endSubmitted;
	ZsJobRef *jobs;		/* the jobs submitted that may not have ended */
	int jobCount, jobCapacity;
	/* shared */
	int failed;		/* atomic: 0, or the code of the first failure */
	ZsChunk *head, *tail;	/* under lock */
	int64_t untaken;	/* under lock */
	struct ZsStream *nextOrphan;	/* under lock */
	int closeSubmittable;	/* an orphan whose close was never submitted (sweepCloses retries it) */
} ZsStream;

/* A job of a stream: one chunk of input */
typedef struct ZsJob {
	ZsStream *stream;
	uint64_t seq;
	int end;
	int ending;		/* a compressor's input is in: ZSTD_e_end until it answers 0 */
	size_t size, pos;
	unsigned char input[];
} ZsJob;

/* The last job of a stream's lane */
typedef struct ZsClose {
	ZsStream *stream;
	int ran;
} ZsClose;

typedef struct {
	ZsStream *stream;	/* NULL when free */
	int64_t generation;
} ZsSlot;

static AsyncOwner *owner;
static int64_t held;		/* atomic */
static int64_t budget = ZS_BUDGET;
static int64_t nonce;
static int nonceRetired;	/* zs_shutdown ran: the next zs_init takes the next nonce */
static ZsSlot *slots;
static int64_t slotCapacity, slotsUsed;	/* slots[0 .. slotsUsed) were handed out once */
static int64_t *freeRing;		/* the free indices, FIFO */
static int64_t freeHead, freeCount;
static int64_t streamCount;
static ZsStream *orphans;		/* under lock */
static int64_t *closes;			/* ids of close jobs not yet discarded */
static int closeCount, closeCapacity;
static ZSTD_CCtx *syncC;
static ZSTD_DCtx *syncD;
static ZSTD_threadPool *pool;
static int64_t poolThreads;

static const AsyncJobKind compressKind;
static const AsyncJobKind decompressKind;
static const AsyncJobKind closeKind;

static void sweepCloses(void);


/*** Errors ***/

static int64_t
zstdError(size_t result)
{
	return ZS_E_ZSTD - (int64_t)ZSTD_getErrorCode(result);
}

ZS_API const char *
zs_error_name(int64_t code)
{
	if (code <= ZS_E_ZSTD - 1 && code > ZS_E_ZSTD - 1000)
		return ZSTD_getErrorString((ZSTD_ErrorCode)(ZS_E_ZSTD - code));
	switch (code) {
	case ASYNC_E_LIMIT: return "too many asynchronous jobs";
	case ASYNC_E_NOMEM: return "out of C memory for an asynchronous job";
	case ASYNC_E_NORUNNER: return "no thread could run the job (or a fork lost it)";
	case ASYNC_E_CLOSING: return "the plugin is being unloaded";
	case ASYNC_E_THREAD: return "called on a thread other than the VM's";
	case ASYNC_E_ARGUMENT: return "bad argument to the asynchronous jobs";
	case ZS_E_OUTPUT_LIMIT: return "the decompressed data is larger than the limit";
	case ZS_E_BUDGET: return "the C memory of the plugin's streams would exceed its budget";
	case ZS_E_NOMEM: return "out of C memory";
	case ZS_E_TRUNCATED: return "the compressed data ends inside a frame";
	case ZS_E_BROKEN: return "an earlier job of the stream failed or was cancelled";
	case ZS_E_NOT_FOUND: return "no such stream";
	case ZS_E_ARGUMENT: return "argument out of range";
	case ZS_E_ENDED: return "the stream has taken its last input";
	case ZS_E_LIMIT: return "too many streams";
	case ZS_E_CLOSED: return "the plugin is not initialised";
	default: return "unknown error";
	}
}

/* The first failure of a stream sticks */
static void
breakStream(ZsStream *stream, int code)
{
	int expected = 0;

	__atomic_compare_exchange_n(&stream->failed, &expected, code, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static void freeContext(ZsStream *stream);

/* Breaks the stream with code and frees its zstd context, which no step of
 * it can use again (enterStep refuses every later one; a decompressor's
 * window is up to 128 MiB), so that held counts what is really held; the
 * output stays for the close */
static int
failStep(ZsStream *stream, int64_t code)
{
	breakStream(stream, (int)code);
	freeContext(stream);
	return (int)code;
}


/*** Memory ***/

/* Counts bytes against the budget; 0, or ZS_E_BUDGET (nothing counted) */
static int
reserve(int64_t bytes)
{
	if (ADD(&held, bytes) > budget) {
		ADD(&held, -bytes);
		return ZS_E_BUDGET;
	}
	return 0;
}

static void
unreserve(int64_t bytes)
{
	ADD(&held, -bytes);
}

static ZsChunk *
newChunk(size_t capacity, int *error)
{
	ZsChunk *chunk;

	if ((*error = reserve((int64_t)capacity)))
		return NULL;
	chunk = malloc(sizeof *chunk + capacity);
	if (!chunk) {
		unreserve((int64_t)capacity);
		*error = ZS_E_NOMEM;
		return NULL;
	}
	chunk->next = NULL;
	chunk->capacity = capacity;
	chunk->size = chunk->taken = 0;
	return chunk;
}

static void
freeChunk(ZsChunk *chunk)
{
	unreserve((int64_t)chunk->capacity);
	free(chunk);
}

/* Appends the chunk being filled to the stream's list (a step); an empty
 * one is freed, a mostly empty one shrunk first */
static void
publish(ZsStream *stream)
{
	ZsChunk *chunk = stream->filling;

	if (!chunk)
		return;
	stream->filling = NULL;
	if (chunk->size == 0) {
		freeChunk(chunk);
		return;
	}
	if (chunk->size < chunk->capacity / 2) {
		ZsChunk *smaller = realloc(chunk, sizeof *chunk + chunk->size);

		if (smaller) {
			unreserve((int64_t)(smaller->capacity - smaller->size));
			chunk = smaller;
			chunk->capacity = chunk->size;
		}
	}
	LOCK();
	if (stream->tail)
		stream->tail->next = chunk;
	else
		stream->head = chunk;
	stream->tail = chunk;
	stream->untaken += (int64_t)chunk->size;
	UNLOCK();
}

/* The chunk being filled, with room; NULL and *error when none can be made */
static ZsChunk *
filling(ZsStream *stream, size_t capacity, int *error)
{
	*error = 0;
	if (stream->filling && stream->filling->size < stream->filling->capacity)
		return stream->filling;
	publish(stream);
	stream->filling = newChunk(capacity, error);
	return stream->filling;
}

/* Counts the size of the stream's zstd context in held, as it is now (a
 * step: zstd allocates in the steps); 0, or ZS_E_BUDGET.  A compressor with
 * zstd workers counts zstd's estimate for its level once per worker and
 * once for itself: ZSTD_sizeof_CCtx would read the contexts that zstd's
 * workers are resetting (a data race, ThreadSanitizer) */
static int
countContext(ZsStream *stream)
{
	int64_t size = stream->contextEstimate ? stream->contextEstimate
		: (int64_t)(stream->cctx ? ZSTD_sizeof_CCtx(stream->cctx) : ZSTD_sizeof_DCtx(stream->dctx));
	int error;

	if (size > stream->contextHeld) {
		if ((error = reserve(size - stream->contextHeld)))
			return error;
	} else
		unreserve(stream->contextHeld - size);
	stream->contextHeld = size;
	return 0;
}

/* Frees the stream's zstd context (and uncounts it) */
static void
freeContext(ZsStream *stream)
{
	ZSTD_freeCCtx(stream->cctx);
	ZSTD_freeDCtx(stream->dctx);
	stream->cctx = NULL;
	stream->dctx = NULL;
	unreserve(stream->contextHeld);
	stream->contextHeld = 0;
}

/* Frees the stream's output: the chunk being filled and the published ones */
static void
freeOutput(ZsStream *stream)
{
	ZsChunk *chunk, *next;

	if (stream->filling)
		freeChunk(stream->filling);
	stream->filling = NULL;
	LOCK();
	chunk = stream->head;
	stream->head = stream->tail = NULL;
	stream->untaken = 0;
	UNLOCK();
	for (; chunk; chunk = next) {
		next = chunk->next;
		freeChunk(chunk);
	}
}

/* Frees the plain memory of a stream whose zstd context is gone */
static void
freeStreamMemory(ZsStream *stream)
{
	freeOutput(stream);
	free(stream->jobs);
	free(stream);
}

/* Frees a stream entirely (VM thread: zs_shutdown, or a stream that never
 * had a job) */
static void
freeStream(ZsStream *stream)
{
	freeContext(stream);
	freeStreamMemory(stream);
}


/*** Handles ***/

static void
initNonce(void)
{
	uint64_t seed;

	if (nonce && nonceRetired) {
		/* initialised again in the same process after zs_shutdown (the builtin
		   plugin of the WebAssembly VMs keeps its statics across unloadModule:):
		   the handles of the earlier load must stay stale, and the slots start
		   again from generation 1, so the nonce moves on (odd, never 0; 32,768
		   loads before it comes back) */
		nonce = ((nonce + 2) & 0xFFFF) | 1;
		nonceRetired = 0;
		return;
	}
	if (nonce)
		return;
	seed = (uint64_t)async_now_ns() ^ ((uint64_t)(uintptr_t)&seed << 9) ^ (uint64_t)(uintptr_t)&nonce;
	seed ^= seed >> 33;
	seed *= 0xff51afd7ed558ccdULL;
	seed ^= seed >> 33;
	nonce = (int64_t)(seed & 0xFFFF) | 1;
}

static ZsStream *
lookup(int64_t handle)
{
	int64_t index, generation;

	if ((handle & ~(((int64_t)1 << 56) - 1)) != ID_TAG || ((handle >> 40) & 0xFFFF) != nonce)
		return NULL;
	index = handle & INDEX_MASK;
	generation = (handle >> INDEX_BITS) & GENERATION_MASK;
	if (index >= slotsUsed || !slots[index].stream || slots[index].generation != generation)
		return NULL;
	return slots[index].stream;
}

/* Gives the stream a handle; ZS_E_LIMIT or ZS_E_NOMEM */
static int64_t
addStream(ZsStream *stream)
{
	int64_t index;

	if (freeCount > 0) {
		index = freeRing[freeHead];
		freeHead = (freeHead + 1) % ZS_MAX_STREAMS;
		freeCount -= 1;
	} else {
		if (slotsUsed >= ZS_MAX_STREAMS)
			return ZS_E_LIMIT;
		if (slotsUsed == slotCapacity) {
			int64_t capacity = slotCapacity ? 2 * slotCapacity : 64;
			ZsSlot *grown = realloc(slots, (size_t)capacity * sizeof *slots);

			if (!grown)
				return ZS_E_NOMEM;
			slots = grown;
			slotCapacity = capacity;
		}
		if (!freeRing && !(freeRing = malloc(ZS_MAX_STREAMS * sizeof *freeRing)))
			return ZS_E_NOMEM;
		index = slotsUsed++;
		slots[index].generation = 0;
	}
	slots[index].generation = (slots[index].generation + 1) & GENERATION_MASK;
	slots[index].stream = stream;
	streamCount += 1;
	stream->handle = ID_TAG | (nonce << 40) | (slots[index].generation << INDEX_BITS) | index;
	return stream->handle;
}

static void
removeStream(ZsStream *stream)
{
	int64_t index = stream->handle & INDEX_MASK;

	slots[index].stream = NULL;
	freeRing[(freeHead + freeCount) % ZS_MAX_STREAMS] = index;
	freeCount += 1;
	streamCount -= 1;
}


/*** The module ***/

ZS_API int
zs_init(AsyncOwner *anOwner)
{
	owner = anOwner;
	initNonce();
	return owner != NULL;
}

ZS_API int64_t
zs_max_workers(void)
{
#if ZS_THREADS
	int64_t info[ASYNC_INFO_SLOTS];

	if (async_info(info, ASYNC_INFO_SLOTS) != ASYNC_INFO_SLOTS || info[ASYNC_INFO_CPUS] < 1)
		return 1;
	return info[ASYNC_INFO_CPUS] < 4 ? info[ASYNC_INFO_CPUS] : 4;
#else
	return 0;
#endif
}

ZS_API void
zs_info(int64_t *info)
{
	if (owner)
		sweepCloses();
	info[ZS_INFO_HELD] = LOAD(&held);
	info[ZS_INFO_BUDGET] = budget;
	info[ZS_INFO_STREAMS] = streamCount;
	info[ZS_INFO_MAX_WORKERS] = zs_max_workers();
	info[ZS_INFO_POOL_THREADS] = pool ? poolThreads : 0;
}

ZS_API void
zs_shutdown(void)
{
	ZsStream *orphan, *next;

	/* async_owner_shutdown released every job: the close jobs that ran freed
	   their streams, the others left them to the orphans */
	for (int64_t i = 0; i < slotsUsed; i++)
		if (slots[i].stream) {
			freeStream(slots[i].stream);
			slots[i].stream = NULL;
		}
	LOCK();
	orphan = orphans;
	orphans = NULL;
	UNLOCK();
	for (; orphan; orphan = next) {
		next = orphan->nextOrphan;
		freeStream(orphan);
	}
	free(slots);
	free(freeRing);
	free(closes);
	slots = NULL;
	freeRing = NULL;
	closes = NULL;
	slotCapacity = slotsUsed = freeHead = freeCount = streamCount = 0;
	nonceRetired = 1;
	closeCount = closeCapacity = 0;
	ZSTD_freeCCtx(syncC);
	ZSTD_freeDCtx(syncD);
	syncC = NULL;
	syncD = NULL;
	/* after every context that referenced it: joins zstd's threads, whose
	   code is in this plugin */
	if (pool)
		ZSTD_freeThreadPool(pool);
	pool = NULL;
	poolThreads = 0;
	owner = NULL;
	budget = ZS_BUDGET;
}

#ifdef ZS_TESTING
ZS_API void
zs_testing_set_budget(int64_t bytes)
{
	budget = bytes;
}

ZS_API int64_t
zs_testing_held(void)
{
	return LOAD(&held);
}
#endif


/*** Synchronous calls ***/

ZS_API int64_t
zs_compress_bound(int64_t size)
{
	size_t bound;

	if (size < 0 || size > ((int64_t)1 << 40))
		return ZS_E_ARGUMENT;
	bound = ZSTD_compressBound((size_t)size);
	if (ZSTD_isError(bound))
		return ZS_E_ARGUMENT;
	return (int64_t)bound;
}

ZS_API int64_t
zs_compress(const void *src, size_t size, int level, void *dst, size_t capacity)
{
	size_t result;

	if (level < ZSTD_minCLevel() || level > ZSTD_maxCLevel())
		return ZS_E_ARGUMENT;
	if (!syncC && !(syncC = ZSTD_createCCtx()))
		return ZS_E_NOMEM;
	ZSTD_CCtx_reset(syncC, ZSTD_reset_session_and_parameters);
	result = ZSTD_CCtx_setParameter(syncC, ZSTD_c_compressionLevel, level);
	if (!ZSTD_isError(result))
		result = ZSTD_CCtx_setParameter(syncC, ZSTD_c_checksumFlag, 1);
	if (!ZSTD_isError(result))
		result = ZSTD_compress2(syncC, dst, capacity, src, size);
	return ZSTD_isError(result) ? zstdError(result) : (int64_t)result;
}

ZS_API int64_t
zs_decompress(const void *src, size_t size, void *dst, size_t capacity)
{
	size_t result;

	if (!syncD && !(syncD = ZSTD_createDCtx()))
		return ZS_E_NOMEM;
	ZSTD_DCtx_reset(syncD, ZSTD_reset_session_and_parameters);
	result = ZSTD_decompressDCtx(syncD, dst, capacity, src, size);
	if (ZSTD_isError(result))
		return ZSTD_getErrorCode(result) == ZSTD_error_dstSize_tooSmall ? ZS_E_OUTPUT_LIMIT : zstdError(result);
	return (int64_t)result;
}

ZS_API int64_t
zs_content_size(const void *src, size_t size)
{
	unsigned long long n = ZSTD_findDecompressedSize(src, size);

	if (n == ZSTD_CONTENTSIZE_ERROR)
		return ZS_E_ZSTD - (int64_t)ZSTD_error_srcSize_wrong;
	if (n == ZSTD_CONTENTSIZE_UNKNOWN || n >= ((unsigned long long)1 << 60))	/* a SmallInteger */
		return -1;
	return (int64_t)n;
}


/*** Streams ***/

static void
createPool(void *threads)
{
	pool = ZSTD_createThreadPool((size_t)*(int64_t *)threads);
}

/* What a compressor with workers counts for its context: zstd's estimate,
 * once per worker and once for itself, for the parameters zstd will use:
 * those of the level for the pledged size when it is known (a small input
 * gets a small window: level 22 with 2 workers for 300 KiB, some 31 MB,
 * not the 2.6 GB of any size), else those of the level */
static int64_t
estimateContext(int level, int workers, int64_t pledgedSize)
{
	size_t one = pledgedSize < 0 ? ZSTD_estimateCStreamSize(level)
		: ZSTD_estimateCStreamSize_usingCParams(
			ZSTD_getCParams(level, pledgedSize ? (unsigned long long)pledgedSize : 1, 0));	/* (0 is unknown there) */

	return (int64_t)one * (1 + workers);
}

ZS_API int64_t
zs_compressor_new(int level, int workers, int checksum, int64_t pledgedSize)
{
	ZsStream *stream;
	size_t result;
	int64_t handle;

	if (!owner)
		return ZS_E_CLOSED;
	if (level < ZSTD_minCLevel() || level > ZSTD_maxCLevel() || workers < 0 || workers > zs_max_workers()
	 || pledgedSize < -1)
		return ZS_E_ARGUMENT;
	sweepCloses();
	if (!(stream = calloc(1, sizeof *stream)))
		return ZS_E_NOMEM;
	if (!(stream->cctx = ZSTD_createCCtx())) {
		free(stream);
		return ZS_E_NOMEM;
	}
	stream->unit = (size_t)(level >= ZS_HIGH_LEVEL ? ZS_HIGH_LEVEL_UNIT : ZS_STEP_UNIT);
	result = ZSTD_CCtx_setParameter(stream->cctx, ZSTD_c_compressionLevel, level);
	if (!ZSTD_isError(result))
		result = ZSTD_CCtx_setParameter(stream->cctx, ZSTD_c_checksumFlag, checksum ? 1 : 0);
	if (!ZSTD_isError(result) && pledgedSize >= 0)
		result = ZSTD_CCtx_setPledgedSrcSize(stream->cctx, (unsigned long long)pledgedSize);
	if (!ZSTD_isError(result) && workers > 0) {
		if (!pool) {
			/* zstd's threads, created now on the VM thread, must not take the
			   image's asynchronous signals (asyncJobs.h, rule 6) */
			int64_t threads = zs_max_workers();

			async_call_masked(createPool, &threads);
			if (pool)
				poolThreads = threads;
		}
		if (!pool) {
			freeStream(stream);
			return ZS_E_NOMEM;
		}
		result = ZSTD_CCtx_setParameter(stream->cctx, ZSTD_c_nbWorkers, workers);
		if (!ZSTD_isError(result))
			result = ZSTD_CCtx_refThreadPool(stream->cctx, pool);
		stream->contextEstimate = estimateContext(level, workers, pledgedSize);
	}
	if (ZSTD_isError(result)) {
		freeStream(stream);
		return zstdError(result);
	}
	/* with workers the context's size is known now (countContext counts this
	   estimate, never ZSTD_sizeof_CCtx): reserved at once when the budget
	   holds it; else the first step reserves it, or fails with ZS_E_BUDGET
	   before zstd allocates (enterStep).  Not a refusal here: a refusal of
	   the budget is a job's failure, -2002, which the image carries (the
	   AsyncJobFailed of Zstd compressAsync:..., the ZstdError code of the
	   synchronous forms) */
	if (stream->contextEstimate && !reserve(stream->contextEstimate))
		stream->contextHeld = stream->contextEstimate;
	if ((handle = addStream(stream)) < 0)
		freeStream(stream);
	return handle;
}

ZS_API int64_t
zs_decompressor_new(int64_t maxOutput, int windowLogMax)
{
	ZsStream *stream;
	size_t result;
	int64_t handle;

	if (!owner)
		return ZS_E_CLOSED;
	if (windowLogMax == 0)
		windowLogMax = ZS_WINDOW_LOG_DEFAULT;
	if (maxOutput < 0 || maxOutput > ((int64_t)1 << 60) || windowLogMax < ZS_WINDOW_LOG_MIN
	 || windowLogMax > ZS_WINDOW_LOG_DEFAULT)
		return ZS_E_ARGUMENT;
	sweepCloses();
	if (!(stream = calloc(1, sizeof *stream)))
		return ZS_E_NOMEM;
	if (!(stream->dctx = ZSTD_createDCtx())) {
		free(stream);
		return ZS_E_NOMEM;
	}
	stream->decompressor = 1;
	stream->maxOutput = maxOutput;
	stream->unit = (size_t)ZS_STEP_UNIT;
	result = ZSTD_DCtx_setParameter(stream->dctx, ZSTD_d_windowLogMax, windowLogMax);
	if (ZSTD_isError(result)) {
		freeStream(stream);
		return zstdError(result);
	}
	if ((handle = addStream(stream)) < 0)
		freeStream(stream);
	return handle;
}

/* Drops the stream's jobs that ended (VM thread).  A job that ended
 * CANCELLED or FAILED breaks the stream: its input is lost (a step breaks
 * the stream when it sees the cancel, but the core ends a job that is
 * cancelled while queued or between two of its steps without another
 * step).  A job whose id the core no longer knows was discarded after its
 * end (AsyncJobs discards a cancelled or failed job at once): it ended
 * well only when doneSeq reached its place (its last step stores doneSeq
 * before the core marks it done) */
static void
trimJobs(ZsStream *stream)
{
	int kept = 0;

	for (int i = 0; i < stream->jobCount; i++) {
		int state = async_state(stream->jobs[i].id, NULL, NULL);

		if (state == ASYNC_QUEUED || state == ASYNC_RUNNING)
			stream->jobs[kept++] = stream->jobs[i];
		else if (state == ASYNC_CANCELLED || state == ASYNC_FAILED
		         || (state < 0 && LOAD(&stream->doneSeq) < stream->jobs[i].seq))
			breakStream(stream, ZS_E_BROKEN);
	}
	stream->jobCount = kept;
}

/* Submits the close job of a stream whose handle is gone, in its lane
 * (after its other jobs); answers whether it was submitted, else the
 * stream stays the caller's */
static int
submitClose(ZsStream *stream)
{
	ZsClose *close;
	int64_t id;

	if (closeCount == closeCapacity) {
		int capacity = closeCapacity ? 2 * closeCapacity : 16;
		int64_t *grown = realloc(closes, (size_t)capacity * sizeof *grown);

		if (!grown)
			return 0;
		closes = grown;
		closeCapacity = capacity;
	}
	if (!(close = calloc(1, sizeof *close)))
		return 0;
	close->stream = stream;
	/* key 0: no job of the image has it (AsyncJobs counts from 1), and the
	   dispatcher drops the record of a key it does not know */
	id = async_submit(owner, &closeKind, close, 0, stream->handle);
	if (id <= 0) {
		free(close);
		return 0;
	}
	closes[closeCount++] = id;
	return 1;
}

/* Discards the close jobs that ended (their releases free the rest of their
 * streams), and submits again the close of the orphans whose close could
 * not be submitted */
static void
sweepCloses(void)
{
	ZsStream *orphan, *next, *kept = NULL;
	int keptCloses = 0;

	for (int i = 0; i < closeCount; i++) {
		if (async_finished_state(owner, closes[i], NULL, NULL))
			async_discard(closes[i]);
		else if (async_state(closes[i], NULL, NULL) >= 0)
			closes[keptCloses++] = closes[i];
	}
	closeCount = keptCloses;
	/* (no async_* call while `lock' is held: the list is taken, then given back) */
	LOCK();
	orphan = orphans;
	orphans = NULL;
	UNLOCK();
	for (; orphan; orphan = next) {
		next = orphan->nextOrphan;
		orphan->nextOrphan = NULL;
		if (orphan->closeSubmittable && submitClose(orphan))
			continue;
		orphan->nextOrphan = kept;
		kept = orphan;
	}
	if (kept) {
		LOCK();
		for (orphan = kept; orphan; orphan = next) {
			next = orphan->nextOrphan;
			orphan->nextOrphan = orphans;
			orphans = orphan;
		}
		UNLOCK();
	}
}

ZS_API int64_t
zs_stream_submit(int64_t handle, const void *bytes, size_t size, int end, int64_t clientKey)
{
	ZsStream *stream;
	ZsJob *job;
	int64_t id;
	int error;

	if (!owner)
		return ZS_E_CLOSED;
	if (!(stream = lookup(handle)))
		return ZS_E_NOT_FOUND;
	if (size > (size_t)ZS_SUBMIT_MAX)
		return ZS_E_ARGUMENT;
	if (stream->endSubmitted)
		return ZS_E_ENDED;
	sweepCloses();
	trimJobs(stream);
	if (LOAD(&stream->failed))
		return ZS_E_BROKEN;
	if (stream->jobCount == stream->jobCapacity) {
		int capacity = stream->jobCapacity ? 2 * stream->jobCapacity : 4;
		ZsJobRef *grown = realloc(stream->jobs, (size_t)capacity * sizeof *grown);

		if (!grown)
			return ZS_E_NOMEM;
		stream->jobs = grown;
		stream->jobCapacity = capacity;
	}
	if ((error = reserve((int64_t)size)))
		return error;
	if (!(job = malloc(sizeof *job + size))) {
		unreserve((int64_t)size);
		return ZS_E_NOMEM;
	}
	job->stream = stream;
	job->seq = stream->submittedSeq + 1;
	job->end = end != 0;
	job->ending = 0;
	job->size = size;
	job->pos = 0;
	if (size)
		memcpy(job->input, bytes, size);
	id = async_submit(owner, stream->decompressor ? &decompressKind : &compressKind, job, clientKey, handle);
	if (id < 0) {
		unreserve((int64_t)size);
		free(job);
		return id;
	}
	stream->submittedSeq += 1;
	stream->jobs[stream->jobCount].id = id;
	stream->jobs[stream->jobCount].seq = job->seq;
	stream->jobCount++;
	if (end)
		stream->endSubmitted = 1;
	return id;
}

ZS_API int64_t
zs_stream_output_size(int64_t handle)
{
	ZsStream *stream = lookup(handle);
	int64_t size;

	if (!stream)
		return ZS_E_NOT_FOUND;
	LOCK();
	size = stream->untaken;
	UNLOCK();
	return size;
}

ZS_API int64_t
zs_stream_take(int64_t handle, void *dst, size_t capacity)
{
	ZsStream *stream = lookup(handle);
	ZsChunk *done = NULL, *chunk;
	size_t copied = 0;

	if (!stream)
		return ZS_E_NOT_FOUND;
	LOCK();
	while (stream->head && copied < capacity) {
		size_t n = stream->head->size - stream->head->taken;

		if (n > capacity - copied)
			n = capacity - copied;
		memcpy((unsigned char *)dst + copied, stream->head->data + stream->head->taken, n);
		copied += n;
		stream->head->taken += n;
		if (stream->head->taken == stream->head->size) {
			chunk = stream->head;
			stream->head = chunk->next;
			if (!stream->head)
				stream->tail = NULL;
			chunk->next = done;
			done = chunk;
		}
	}
	stream->untaken -= (int64_t)copied;
	UNLOCK();
	for (; done; done = chunk) {
		chunk = done->next;
		freeChunk(done);
	}
	return (int64_t)copied;
}

ZS_API int
zs_stream_free(int64_t handle)
{
	ZsStream *stream = lookup(handle);

	if (!stream)
		return ZS_E_NOT_FOUND;
	removeStream(stream);
	sweepCloses();
	if (stream->submittedSeq == 0 && !stream->jobCount) {
		/* no job ever ran: nothing works on the context */
		freeStream(stream);
		return 1;
	}
	for (int i = 0; i < stream->jobCount; i++)
		async_cancel(stream->jobs[i].id);
	stream->jobCount = 0;
	if (!submitClose(stream)) {
		/* no close job (no memory, too many jobs, the owner closing): its
		   jobs may still run, so it is never freed here; sweepCloses submits
		   its close again (or zs_shutdown frees it) */
		stream->closeSubmittable = 1;
		LOCK();
		stream->nextOrphan = orphans;
		orphans = stream;
		UNLOCK();
	}
	return 1;
}


/*** Steps ***/

/* The checks at the start of every step of a stream's job: 0 to go on, else
 * the step's answer */
static int
enterStep(ZsJob *job, const AsyncStepContext *ctx)
{
	ZsStream *stream = job->stream;

	if (LOAD(&stream->failed))
		return ZS_E_BROKEN;
	if (job->seq != LOAD(&stream->doneSeq) + 1)
		/* an earlier job ended without its work done (cancelled while queued) */
		return failStep(stream, ZS_E_BROKEN);
	if (async_cancelled(ctx)) {
		breakStream(stream, ZS_E_BROKEN);
		return ASYNC_STEP_MORE;
	}
	/* a compressor with workers whose estimate the budget could not hold
	   when it was made: reserved now, before zstd allocates, or the job
	   fails with ZS_E_BUDGET */
	if (stream->contextHeld < stream->contextEstimate) {
		int error = countContext(stream);

		if (error)
			return failStep(stream, error);
	}
	return 0;
}

static int
jobDone(ZsJob *job, const AsyncStepContext *ctx)
{
	ZsStream *stream = job->stream;
	int error;

	publish(stream);
	if ((error = countContext(stream)))
		return failStep(stream, error);
	async_set_progress(ctx, stream->produced);
	STORE(&stream->doneSeq, job->seq);
	return ASYNC_STEP_DONE;
}

static int
stepMore(ZsJob *job, const AsyncStepContext *ctx)
{
	int error;

	publish(job->stream);
	if ((error = countContext(job->stream)))
		return failStep(job->stream, error);
	async_set_progress(ctx, job->stream->produced);
	return ASYNC_STEP_MORE;
}

static int
compressStep(void *data, const AsyncStepContext *ctx)
{
	ZsJob *job = data;
	ZsStream *stream = job->stream;
	size_t window = ZSTD_CStreamOutSize(), last;
	int answer, error;

	if ((answer = enterStep(job, ctx)))
		return answer;
	if (!job->ending) {
		/* at most one unit of input per step, a block at a time (a block of
		   a high level takes long on WebAssembly: the deadline is checked
		   between blocks) */
		last = job->pos + stream->unit < job->size ? job->pos + stream->unit : job->size;
		while (job->pos < last) {
			size_t block = ZSTD_BLOCKSIZE_MAX, before = job->pos;
			ZSTD_inBuffer in = { job->input, job->pos + block < last ? job->pos + block : last, job->pos };

			while (in.pos < in.size) {
				ZsChunk *chunk = filling(stream, window, &error);
				ZSTD_outBuffer out;
				size_t result;

				if (!chunk)
					return failStep(stream, error);
				out.dst = chunk->data;
				out.size = chunk->capacity;
				out.pos = chunk->size;
				result = ZSTD_compressStream2(stream->cctx, &out, &in, ZSTD_e_continue);
				stream->produced += (int64_t)(out.pos - chunk->size);
				chunk->size = out.pos;
				if (ZSTD_isError(result))
					return failStep(stream, zstdError(result));
			}
			job->pos = in.pos;
			if (job->pos == before)
				break;
			if (job->pos < job->size && async_cancelled(ctx)) {
				/* the rest of this input is lost: the stream cannot go on */
				breakStream(stream, ZS_E_BROKEN);
				return stepMore(job, ctx);
			}
			if (job->pos < job->size && async_now_ns() >= ctx->deadlineNs)
				return stepMore(job, ctx);
		}
		if (job->pos < job->size)
			return stepMore(job, ctx);
		if (!job->end)
			return jobDone(job, ctx);
		job->ending = 1;
	}
	/* the frame's end: until zstd has flushed everything */
	for (;;) {
		ZsChunk *chunk = filling(stream, window, &error);
		ZSTD_inBuffer none = { NULL, 0, 0 };
		ZSTD_outBuffer out;
		size_t result;

		if (!chunk)
			return failStep(stream, error);
		out.dst = chunk->data;
		out.size = chunk->capacity;
		out.pos = chunk->size;
		result = ZSTD_compressStream2(stream->cctx, &out, &none, ZSTD_e_end);
		stream->produced += (int64_t)(out.pos - chunk->size);
		chunk->size = out.pos;
		if (ZSTD_isError(result))
			return failStep(stream, zstdError(result));
		if (result == 0)
			return jobDone(job, ctx);
		if (async_cancelled(ctx)) {
			breakStream(stream, ZS_E_BROKEN);
			return stepMore(job, ctx);
		}
		if (async_now_ns() >= ctx->deadlineNs)
			return stepMore(job, ctx);
	}
}

static int
decompressStep(void *data, const AsyncStepContext *ctx)
{
	ZsJob *job = data;
	ZsStream *stream = job->stream;
	ZSTD_inBuffer in = { job->input, job->size, job->pos };
	int64_t made = 0;
	int answer, error;

	if ((answer = enterStep(job, ctx)))
		return answer;
	for (;;) {
		int64_t left = stream->maxOutput - stream->produced;	/* >= 0 */
		size_t room = (size_t)(left < (int64_t)stream->unit ? left + 1 : (int64_t)stream->unit);
		ZsChunk *chunk = filling(stream, room, &error);
		ZSTD_outBuffer out;
		size_t result, before, outBefore;
		int full;

		if (!chunk)
			return failStep(stream, error);
		out.dst = chunk->data;
		out.pos = chunk->size;
		/* never more than one byte past the cap, in a chunk made for more */
		out.size = chunk->capacity - chunk->size < room ? chunk->capacity : chunk->size + room;
		outBefore = out.pos;
		before = in.pos;
		result = ZSTD_decompressStream(stream->dctx, &out, &in);
		job->pos = in.pos;
		made += (int64_t)(out.pos - chunk->size);
		stream->produced += (int64_t)(out.pos - chunk->size);
		chunk->size = out.pos;
		if (ZSTD_isError(result))
			return failStep(stream, zstdError(result));
		if (stream->produced > stream->maxOutput)
			return failStep(stream, ZS_E_OUTPUT_LIMIT);
		/* (a call that took and made nothing, at the end of the input,
		   says how much a next frame needs: no frame was started) */
		if (in.pos != before || out.pos != outBefore)
			stream->frameLeft = result;
		full = out.pos == out.size;
		if (in.pos == in.size && !full)
			break;
		if (async_cancelled(ctx)) {
			breakStream(stream, ZS_E_BROKEN);
			return stepMore(job, ctx);
		}
		/* at most about one window of output per step */
		if (made >= (int64_t)stream->unit || async_now_ns() >= ctx->deadlineNs)
			return stepMore(job, ctx);
	}
	if (job->end && stream->frameLeft != 0)
		return failStep(stream, ZS_E_TRUNCATED);
	return jobDone(job, ctx);
}

static void
jobRelease(void *data)
{
	ZsJob *job = data;

	unreserve((int64_t)job->size);
	free(job);
}

/* The last job of a stream's lane: frees the zstd context on the pool
 * thread (with zstd workers, freeing waits for them), then the output that
 * was never taken, so that it is not held until the job is discarded (at
 * the next call that sweeps) */
static int
closeStep(void *data, const AsyncStepContext *ctx)
{
	ZsClose *close = data;

	(void)ctx;
	freeContext(close->stream);
	freeOutput(close->stream);
	close->ran = 1;
	return ASYNC_STEP_DONE;
}

static void
closeRelease(void *data)
{
	ZsClose *close = data;

	if (close->ran)
		freeStreamMemory(close->stream);
	else {
		/* cancelled before its step (the owner is being shut down): the
		   context may be in use by zstd's workers, zs_shutdown frees it */
		LOCK();
		close->stream->nextOrphan = orphans;
		orphans = close->stream;
		UNLOCK();
	}
	free(close);
}

static const AsyncJobKind compressKind = { "zstd.compress", compressStep, jobRelease };
static const AsyncJobKind decompressKind = { "zstd.decompress", decompressStep, jobRelease };
static const AsyncJobKind closeKind = { "zstd.close", closeStep, closeRelease };
