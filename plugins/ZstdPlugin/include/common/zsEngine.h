/* zsEngine.h -- the engine of the ZstdPlugin (src/engine/zsEngine.c): zstd
 * 1.6.0 behind calls that know nothing of the VM.  The glue
 * (src/common/ZstdPlugin.c) reads the arguments of a primitive, calls one of
 * these, and answers or fails; the C tests (tests/) call them directly.
 *
 * Every function runs on the VM thread (the thread of the AsyncOwner),
 * except the step and release functions of the jobs, which the asynchronous
 * jobs of the VM core (include/pharovm/asyncJobs.h) run: steps on a pool
 * thread natively (in vm_resume on Emscripten, and in the slice runner with
 * threads: 0), releases on the VM thread.
 *
 * Synchronous calls (zs_compress, zs_decompress) work on the caller's
 * memory with one zstd context of each kind kept for them; they are for
 * small inputs (the glue refuses more than ZS_SYNC_MAX bytes of input).
 *
 * Streams (zs_compressor_new, zs_decompressor_new) take their input in
 * chunks of at most ZS_SUBMIT_MAX bytes, each copied at the submit and
 * worked on by one job; the jobs of a stream run one at a time, in submit
 * order (their lane is the stream's handle).  Their output is appended to
 * the stream's list of chunks, which zs_stream_take copies into the image's
 * memory.  A stream's last job takes end = 1 (a compressor ends its frame,
 * a decompressor checks that its input ended at the end of a frame).  A job
 * that fails, or is cancelled, breaks its stream: every later job of it
 * fails with ZS_E_BROKEN, and so does a job that finds that an earlier one
 * did not finish (one cancelled while queued).  zs_stream_free cancels the
 * stream's jobs and frees its zstd context in a last job of its lane, on the
 * pool thread (freeing a context that has zstd workers waits for them); the
 * plugin discards that job itself.
 *
 * Handles are SmallIntegers, (1 << 56) | nonce16 << 40 | generation20 << 20
 * | index20 (the scheme of the jobs' ids), at most ZS_MAX_STREAMS streams;
 * a stale handle answers ZS_E_NOT_FOUND.
 *
 * Errors are negative: those of the asynchronous jobs (ASYNC_E_*, -1 ..
 * -99), those of zstd (ZS_E_ZSTD - its ZSTD_ErrorCode, -1001 .. -1999), and
 * the engine's (ZS_E_*, -2001 ..).  zs_error_name names each.  The C memory
 * that the streams hold (inputs not yet worked on, outputs not yet taken)
 * counts against a budget (2 GiB natively, 256 MiB on Emscripten).
 */

#ifndef ZS_ENGINE_H
#define ZS_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "pharovm/asyncJobs.h"

/* hidden in the plugin; tests/run-c-tests.sh's unload lane exports them */
#ifndef ZS_API
# if defined(__GNUC__) && !defined(_WIN32)
#  define ZS_API __attribute__((visibility("hidden")))
# else
#  define ZS_API
# endif
#endif

#define ZS_PROTOCOL 1
#define ZS_VERSION "ZstdPlugin 1.0"

#define ZS_SYNC_MAX ((int64_t)256 * 1024)	/* the largest input of a synchronous call */
#define ZS_SUBMIT_MAX ((int64_t)1024 * 1024)	/* the largest input of a stream's job */
#define ZS_MAX_STREAMS 65536
#define ZS_WINDOW_LOG_DEFAULT 27
#define ZS_WINDOW_LOG_MIN 10
#define ZS_HIGH_LEVEL 16			/* from this level on, steps of ZS_HIGH_LEVEL_UNIT */
#define ZS_HIGH_LEVEL_UNIT ((int64_t)128 * 1024)

#ifdef __EMSCRIPTEN__
# define ZS_STEP_UNIT ((int64_t)256 * 1024)
# define ZS_BUDGET ((int64_t)256 * 1024 * 1024)
#else
# define ZS_STEP_UNIT ((int64_t)1024 * 1024)
# define ZS_BUDGET ((int64_t)2 * 1024 * 1024 * 1024)
#endif

/* The engine's errors */
#define ZS_E_ZSTD         (-1000)	/* - a ZSTD_ErrorCode: zstd refused (a corrupt frame, a bad parameter, ...) */
#define ZS_E_OUTPUT_LIMIT (-2001)	/* the decompressed output is larger than the cap (or than the destination) */
#define ZS_E_BUDGET       (-2002)	/* the C memory that the streams hold would exceed the budget */
#define ZS_E_NOMEM        (-2003)	/* malloc failed */
#define ZS_E_TRUNCATED    (-2004)	/* a decompressor's input ended inside a frame */
#define ZS_E_BROKEN       (-2005)	/* an earlier job of the stream failed or was cancelled */
#define ZS_E_NOT_FOUND    (-2006)	/* no such stream (stale, freed, or not a handle) */
#define ZS_E_ARGUMENT     (-2007)	/* a level, worker count, size or cap out of range */
#define ZS_E_ENDED        (-2008)	/* the stream took its last input already */
#define ZS_E_LIMIT        (-2009)	/* ZS_MAX_STREAMS streams are open */
#define ZS_E_CLOSED       (-2010)	/* the plugin is not initialised (or was shut down) */

/* zs_info's slots */
enum { ZS_INFO_HELD = 0, ZS_INFO_BUDGET, ZS_INFO_STREAMS, ZS_INFO_MAX_WORKERS, ZS_INFO_POOL_THREADS, ZS_INFO_SLOTS };

/* The module */
ZS_API int     zs_init(AsyncOwner *owner);	/* 1, or 0 without an owner */
ZS_API void    zs_shutdown(void);		/* after async_owner_shutdown: frees every stream,
						   the contexts and zstd's thread pool (joining its threads) */
ZS_API void    zs_info(int64_t *slots);		/* ZS_INFO_SLOTS values */
ZS_API int64_t zs_max_workers(void);		/* min(4, CPUs) natively, 0 on Emscripten */
ZS_API const char *zs_error_name(int64_t code);

/* Synchronous calls: a count, or a negative error */
ZS_API int64_t zs_compress_bound(int64_t size);	/* ZS_E_ARGUMENT when too large */
ZS_API int64_t zs_compress(const void *src, size_t size, int level, void *dst, size_t capacity);
ZS_API int64_t zs_decompress(const void *src, size_t size, void *dst, size_t capacity);
ZS_API int64_t zs_content_size(const void *src, size_t size);	/* of all the frames, -1 when one does not say */

/* Streams: a handle (> 0), or a negative error */
ZS_API int64_t zs_compressor_new(int level, int workers, int checksum, int64_t pledgedSize);
ZS_API int64_t zs_decompressor_new(int64_t maxOutput, int windowLogMax);
ZS_API int64_t zs_stream_submit(int64_t handle, const void *bytes, size_t size, int end, int64_t clientKey);
						/* the job's id, or an error (ASYNC_E_* of the submit included) */
ZS_API int64_t zs_stream_output_size(int64_t handle);
ZS_API int64_t zs_stream_take(int64_t handle, void *dst, size_t capacity);	/* the bytes copied (and freed) */
ZS_API int     zs_stream_free(int64_t handle);	/* 1, or ZS_E_NOT_FOUND */

#ifdef ZS_TESTING
ZS_API void    zs_testing_set_budget(int64_t budget);	/* the budget, until zs_shutdown */
ZS_API int64_t zs_testing_held(void);
#endif

#endif /* ZS_ENGINE_H */
