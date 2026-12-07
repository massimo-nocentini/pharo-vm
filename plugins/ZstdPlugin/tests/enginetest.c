/* enginetest.c -- the tests of the ZstdPlugin's engine (src/engine/zsEngine.c)
 * on the asynchronous jobs of the VM core (src/common/sqAsyncJobs.c), the
 * calling thread playing the VM thread; run by tests/run-c-tests.sh.
 *
 *   enginetest unit                      every case
 *   enginetest differential CLI DIR      the engine against the zstd CLI
 *                                        built from the pin (DIR: scratch)
 *
 * Built natively with the pool (ASYNC_THREADS 1), with -DASYNC_THREADS=0
 * (the slice runner alone, as on Emscripten: the waits run the slices), and
 * by emcc.  Prints one line per case and "enginetest: N checks, 0 failed"
 * last; exits 1 when a check fails.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pharovm/asyncJobs.h"
#include "zsEngine.h"

#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"
#include "zstd_errors.h"

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
# include <dirent.h>
# include <pthread.h>
# include <sys/prctl.h>
# define HAVE_TASKS 1
#else
# define HAVE_TASKS 0
#endif

#ifndef ASYNC_THREADS
# ifdef __EMSCRIPTEN__
#  define ASYNC_THREADS 0
# else
#  define ASYNC_THREADS 1
# endif
#endif

static long checks, failures;
static const char *currentCase = "";
static AsyncOwner *owner;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		printf("FAILED %s:%d (%s): ", __FILE__, __LINE__, currentCase); \
		printf(__VA_ARGS__); \
		printf("\n"); \
		fflush(stdout); \
	} \
} while (0)


/*** The VM side: the stub of signalSemaphoreWithIndex ***/

/* The pool's semaphore (index 1, async_configure): a counter and a
 * condition variable, waited on by waitJob as the image's dispatcher waits */
#if ASYNC_THREADS
# include <pthread.h>
static pthread_mutex_t signalLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t signalled = PTHREAD_COND_INITIALIZER;
static int signals;
#endif

intptr_t signalSemaphoreWithIndex(intptr_t index);
intptr_t
signalSemaphoreWithIndex(intptr_t index)
{
	(void)index;
#if ASYNC_THREADS
	pthread_mutex_lock(&signalLock);
	signals++;
	pthread_cond_signal(&signalled);
	pthread_mutex_unlock(&signalLock);
#endif
	return 1;
}

#if ASYNC_THREADS
/* Waits for a signal of the pool's semaphore, at most 1 ms */
static void
waitSignal(void)
{
	struct timespec until;

	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_nsec += 1000000;
	if (until.tv_nsec >= 1000000000) {
		until.tv_sec += 1;
		until.tv_nsec -= 1000000000;
	}
	pthread_mutex_lock(&signalLock);
	if (signals == 0)
		pthread_cond_timedwait(&signalled, &signalLock, &until);
	signals = 0;
	pthread_mutex_unlock(&signalLock);
}
#endif


/*** Helpers ***/

static double
nowMs(void)
{
	return (double)async_now_ns() / 1e6;
}

static void
start(void)
{
	owner = async_owner_new("enginetest");
	CHECK(owner != NULL, "async_owner_new");
	async_configure(-1, 1);
	CHECK(zs_init(owner) == 1, "zs_init");
}

/* The owner shut down, then the engine: nothing held after */
static void
stop(void)
{
	async_owner_shutdown(owner);
	owner = NULL;
	zs_shutdown();
	CHECK(zs_testing_held() == 0, "held after zs_shutdown: %lld", (long long)zs_testing_held());
}

static void
sleepMs(int ms)
{
	struct timespec ts = { 0, ms * 1000000L };

	nanosleep(&ts, NULL);
}

/* Drains the completion ring, as the image's dispatcher does: a job's slot
 * is free only once its record left the ring */
static void
drain(void)
{
	int64_t records[3 * 64];

	while (async_next_finished(records, 64) > 0)
		;
}

/* Waits until the job ended (60 s at most), discards it, answers its state */
static int
waitJob(int64_t id, int64_t *value)
{
	int64_t v = 0;
	int state;
	double deadline = nowMs() + 60000;

	for (;;) {
		state = async_state(id, &v, NULL);
		if (state < 0 || state >= ASYNC_DONE || nowMs() > deadline)
			break;
#if ASYNC_THREADS
		drain();
		waitSignal();
#else
		async_run_slice(5000000);
#endif
	}
	if (value)
		*value = v;
	async_discard(id);
	drain();
	return state;
}

/* Everything the stream made, appended to *out (realloc'd) */
static void
takeAll(int64_t handle, unsigned char **out, size_t *size)
{
	int64_t n = zs_stream_output_size(handle);

	CHECK(n >= 0, "output size %lld", (long long)n);
	if (n <= 0)
		return;
	*out = realloc(*out, *size + (size_t)n + 1);
	CHECK(zs_stream_take(handle, *out + *size, (size_t)n) == n, "take");
	*size += (size_t)n;
}

/* A stream's run: the input in jobs of chunk bytes, at most two in flight,
 * the output taken as it comes.  Answers the state of the first job that
 * did not end DONE (else DONE), *value its value (else the last job's); *out
 * (malloc'd) the output. */
static int
runStream(int64_t handle, const unsigned char *in, size_t size, size_t chunk, unsigned char **out, size_t *outSize,
          int64_t *value)
{
	int64_t ids[2] = { 0, 0 }, v = 0, firstValue = 0;
	size_t pos = 0;
	int state = ASYNC_DONE, k = 0, end, s;

	*out = NULL;
	*outSize = 0;
	do {
		size_t n = size - pos < chunk ? size - pos : chunk;

		end = pos + n == size;
		if (ids[k % 2]) {
			s = waitJob(ids[k % 2], &v);
			ids[k % 2] = 0;
			takeAll(handle, out, outSize);
			if (s != ASYNC_DONE && state == ASYNC_DONE) {
				state = s;
				firstValue = v;
			}
			if (state != ASYNC_DONE)
				break;
		}
		ids[k % 2] = zs_stream_submit(handle, in + pos, n, end, 1000 + k);
		if (ids[k % 2] <= 0) {
			printf("   submit %d of the stream failed: %lld (%s)\n", k, (long long)ids[k % 2], zs_error_name(ids[k % 2]));
			ids[k % 2] = 0;
			state = -1;
			break;
		}
		pos += n;
		k++;
	} while (!end);
	for (int i = 0; i < 2; i++) {
		int j = (k + i) % 2;

		if (ids[j]) {
			s = waitJob(ids[j], &v);
			if (s != ASYNC_DONE && state == ASYNC_DONE) {
				state = s;
				firstValue = v;
			}
		}
	}
	takeAll(handle, out, outSize);
	if (value)
		*value = state == ASYNC_DONE ? v : firstValue;
	return state;
}

static int
compressStream(const unsigned char *in, size_t size, int level, int workers, int checksum, int64_t pledged, size_t chunk,
               unsigned char **out, size_t *outSize, int64_t *value)
{
	int64_t h = zs_compressor_new(level, workers, checksum, pledged);
	int state;

	CHECK(h > 0, "compressor level %d workers %d: %lld", level, workers, (long long)h);
	if (h <= 0)
		return -1;
	state = runStream(h, in, size, chunk, out, outSize, value);
	CHECK(zs_stream_free(h) == 1, "free");
	return state;
}

static int
decompressStream(const unsigned char *in, size_t size, int64_t cap, int windowLog, size_t chunk, unsigned char **out,
                 size_t *outSize, int64_t *value)
{
	int64_t h = zs_decompressor_new(cap, windowLog);
	int state;

	CHECK(h > 0, "decompressor: %lld", (long long)h);
	if (h <= 0)
		return -1;
	state = runStream(h, in, size, chunk, out, outSize, value);
	CHECK(zs_stream_free(h) == 1, "free");
	return state;
}

/* Data: 0 zeros, 1 text-like, 2 random */
static unsigned char *
makeData(int kind, size_t size, uint64_t seed)
{
	unsigned char *p = malloc(size ? size : 1);
	static const char words[] = "the quick brown fox jumps over the lazy dog; Smalltalk printString yourself ifNil: ";
	uint64_t x = seed * 0x9E3779B97F4A7C15ULL + 1;

	for (size_t i = 0; i < size; i++) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		p[i] = kind == 0 ? 0 : kind == 1 ? (unsigned char)words[(i / 7 + (x % 3 == 0 ? x % 11 : 0)) % (sizeof words - 1)]
		     : (unsigned char)(x >> 24);
	}
	return p;
}

static int
sameBytes(const unsigned char *a, size_t na, const unsigned char *b, size_t nb)
{
	return na == nb && (na == 0 || memcmp(a, b, na) == 0);
}

#if HAVE_TASKS && ASYNC_THREADS
/* The threads of the process whose name is name (or all, for NULL) */
static int
countTasks(const char *name)
{
	DIR *dir = opendir("/proc/self/task");
	struct dirent *entry;
	int n = 0;

	if (!dir)
		return -1;
	while ((entry = readdir(dir))) {
		char path[300], comm[64] = "";
		FILE *f;

		if (entry->d_name[0] == '.')
			continue;
		snprintf(path, sizeof path, "/proc/self/task/%s/comm", entry->d_name);
		if ((f = fopen(path, "r"))) {
			if (fgets(comm, sizeof comm, f))
				comm[strcspn(comm, "\n")] = 0;
			fclose(f);
		}
		if (!name || strcmp(comm, name) == 0)
			n++;
	}
	closedir(dir);
	return n;
}
#endif


/*** Cases ***/

static void
caseErrors(void)
{
	currentCase = "errors";
	CHECK(strcmp(zs_error_name(ZS_E_OUTPUT_LIMIT), "the decompressed data is larger than the limit") == 0, "name");
	CHECK(strcmp(zs_error_name(ZS_E_ZSTD - ZSTD_error_prefix_unknown), "Unknown frame descriptor") == 0, "%s",
		zs_error_name(ZS_E_ZSTD - ZSTD_error_prefix_unknown));
	for (int64_t code = -1; code >= -2100; code--)
		CHECK(zs_error_name(code) != NULL && zs_error_name(code)[0], "name of %lld", (long long)code);
	CHECK(strcmp(zs_error_name(ASYNC_E_CLOSING), "the plugin is being unloaded") == 0, "closing");
	CHECK(strcmp(zs_error_name(12345), "unknown error") == 0, "unknown");
	printf("   (errors: every code from -1 to -2100 has a name)\n");
}

static void
caseSync(void)
{
	static const size_t sizes[] = { 0, 1, 1000, 100000, 262144 };
	static const int levels[] = { -5, 1, 3, 9, 19, 22 };
	int64_t r;

	currentCase = "sync";
	CHECK(zs_compress_bound(0) > 0 && zs_compress_bound(1000) >= 1000, "bound");
	CHECK(zs_compress_bound(-1) == ZS_E_ARGUMENT && zs_compress_bound((int64_t)1 << 41) == ZS_E_ARGUMENT, "bound range");
	for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
		for (int kind = 0; kind < 3; kind++) {
			size_t n = sizes[s], bound = (size_t)zs_compress_bound((int64_t)n);
			unsigned char *in = makeData(kind, n, s * 3 + (size_t)kind), *z = malloc(bound), *back = malloc(n + 1);

			for (size_t l = 0; l < sizeof levels / sizeof levels[0]; l++) {
				int64_t m = zs_compress(in, n, levels[l], z, bound);

				CHECK(m > 0, "compress %zu kind %d level %d: %lld", n, kind, levels[l], (long long)m);
				if (m <= 0)
					continue;
				CHECK(zs_content_size(z, (size_t)m) == (int64_t)n, "content size");
				r = zs_decompress(z, (size_t)m, back, n);
				CHECK(r == (int64_t)n && sameBytes(back, n, in, n), "round trip %zu kind %d level %d: %lld", n, kind,
					levels[l], (long long)r);
				if (n > 0) {
					r = zs_decompress(z, (size_t)m, back, n - 1);
					CHECK(r == ZS_E_OUTPUT_LIMIT, "small destination: %lld", (long long)r);
				}
				r = zs_compress(in, n, levels[l], z, 4);
				CHECK(r == ZS_E_ZSTD - ZSTD_error_dstSize_tooSmall, "compress into 4 bytes: %lld", (long long)r);
			}
			free(in);
			free(z);
			free(back);
		}
	CHECK(zs_compress("x", 1, 23, (unsigned char[64]){ 0 }, 64) == ZS_E_ARGUMENT, "level 23");
	r = zs_decompress("not zstd at all", 15, (unsigned char[64]){ 0 }, 64);
	CHECK(r == ZS_E_ZSTD - ZSTD_error_prefix_unknown, "garbage: %lld", (long long)r);
	CHECK(zs_content_size("not zstd at all", 15) < -1000, "content size of garbage");
	printf("   (sync: 5 sizes x 3 kinds x 6 levels round trips, caps, errors)\n");
}

/* The streams: every combination of size, kind, level, workers and chunking,
 * both ways, and across the synchronous calls */
static void
caseStreams(void)
{
	static const size_t sizes[] = { 0, 1, 70000, 3 * 1024 * 1024 + 17 };
	static const int levels[] = { 1, 3, 19 };
	static const size_t chunks[] = { 1, 4093, 1024 * 1024 };
	int maxWorkers = (int)zs_max_workers(), runs = 0;

	currentCase = "streams";
	for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
		for (int kind = 1; kind < 3; kind++) {
			size_t n = sizes[s];
			unsigned char *in = makeData(kind, n, 77 + s);

			for (size_t l = 0; l < sizeof levels / sizeof levels[0]; l++)
				for (int w = 0; w <= (maxWorkers > 0 ? 1 : 0); w++)
					for (size_t c = 0; c < sizeof chunks / sizeof chunks[0]; c++) {
						size_t chunk = chunks[c], zn = 0, bn = 0;
						unsigned char *z = NULL, *back = NULL;
						int64_t value = 0;
						int workers = w ? maxWorkers : 0, state;

						if (chunk == 1 && n > 70000)
							continue;	/* 3 M jobs */
						if (levels[l] == 19 && n > 70000 && c != 2)
							continue;
						state = compressStream(in, n, levels[l], workers, (int)(c & 1), c == 2 ? (int64_t)n : -1, chunk,
							&z, &zn, &value);
						CHECK(state == ASYNC_DONE && value == (int64_t)zn, "compress %zu/%d level %d workers %d chunk %zu: state %d value %lld size %zu",
							n, kind, levels[l], workers, chunk, state, (long long)value, zn);
						size_t dchunk = c == 2 ? 4093 : chunks[c + 1];

						state = decompressStream(z, zn, (int64_t)n, 0, dchunk, &back, &bn, &value);
						CHECK(state == ASYNC_DONE && value == (int64_t)n && sameBytes(back, bn, in, n),
							"decompress %zu/%d level %d workers %d chunk %zu: state %d value %lld size %zu", n, kind, levels[l],
							workers, dchunk, state, (long long)value, bn);
						if (zn <= (size_t)ZS_SYNC_MAX) {
							unsigned char *sync = malloc(n + 1);

							CHECK(zs_decompress(z, zn, sync, n) == (int64_t)n && sameBytes(sync, n, in, n), "sync of streamed");
							free(sync);
						}
						free(z);
						free(back);
						runs++;
					}
			if (n <= (size_t)ZS_SYNC_MAX) {
				size_t bound = (size_t)zs_compress_bound((int64_t)n), bn = 0;
				unsigned char *z = malloc(bound), *back = NULL;
				int64_t m = zs_compress(in, n, 3, z, bound), value;

				CHECK(decompressStream(z, (size_t)m, (int64_t)n, 0, 333, &back, &bn, &value) == ASYNC_DONE
					&& sameBytes(back, bn, in, n), "streamed of sync");
				free(z);
				free(back);
			}
			free(in);
		}
	printf("   (streams: %d round trips, max workers %d)\n", runs, maxWorkers);
}

/* Frames concatenated, skippable frames, and a cap exactly at the size */
static void
caseFrames(void)
{
	unsigned char *a = makeData(1, 50000, 5), *b = makeData(2, 30000, 6), *z, *back = NULL, *both;
	size_t bound = (size_t)zs_compress_bound(50000) * 2 + 64, n1, n2, bn = 0;
	int64_t value;
	static const unsigned char skippable[16] = { 0x50, 0x2A, 0x4D, 0x18, 8, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };

	currentCase = "frames";
	z = malloc(bound + 16);
	n1 = (size_t)zs_compress(a, 50000, 3, z, bound);
	memcpy(z + n1, skippable, 16);
	n2 = (size_t)zs_compress(b, 30000, 1, z + n1 + 16, bound - n1);
	both = malloc(80000);
	memcpy(both, a, 50000);
	memcpy(both + 50000, b, 30000);
	CHECK(zs_content_size(z, n1 + 16 + n2) == 80000, "content size of two frames");
	CHECK(decompressStream(z, n1 + 16 + n2, 80000, 0, 1000, &back, &bn, &value) == ASYNC_DONE
		&& sameBytes(back, bn, both, 80000), "two frames and a skippable one, cap exact");
	free(back);
	back = NULL;
	CHECK(decompressStream(z, n1 + 16 + n2, 79999, 0, 1000, &back, &bn, &value) == ASYNC_FAILED
		&& value == ZS_E_OUTPUT_LIMIT && bn <= 79999 + 1, "cap one byte short: %lld, %zu", (long long)value, bn);
	free(back);
	back = NULL;
	CHECK(decompressStream(z, n1 - 10, 80000, 0, 1000, &back, &bn, &value) == ASYNC_FAILED && value == ZS_E_TRUNCATED,
		"truncated: %lld", (long long)value);
	free(back);
	back = NULL;
	CHECK(decompressStream(z, 0, 10, 0, 1000, &back, &bn, &value) == ASYNC_DONE && bn == 0, "empty input");
	free(back);
	back = NULL;
	memset(z, 0x41, 64);
	CHECK(decompressStream(z, 64, 1000, 0, 1000, &back, &bn, &value) == ASYNC_FAILED
		&& value == ZS_E_ZSTD - ZSTD_error_prefix_unknown, "garbage: %lld", (long long)value);
	free(back);
	free(a);
	free(b);
	free(z);
	free(both);
	printf("   (frames: concatenated, skippable, exact cap, truncated, empty, garbage)\n");
}

/* A frame whose window is larger than the decompressor's windowLogMax */
static void
caseWindow(void)
{
	size_t n = 3 << 20, bound = ZSTD_compressBound(n), zn, bn = 0;
	unsigned char *in = makeData(2, n, 9), *z = malloc(bound), *back = NULL;
	ZSTD_CCtx *cctx = ZSTD_createCCtx();
	int64_t value;

	currentCase = "window";
	ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, 22);
	zn = ZSTD_compress2(cctx, z, bound, in, n);
	ZSTD_freeCCtx(cctx);
	CHECK(!ZSTD_isError(zn), "compress");
	CHECK(decompressStream(z, zn, (int64_t)n, 20, 1 << 20, &back, &bn, &value) == ASYNC_FAILED
		&& value == ZS_E_ZSTD - ZSTD_error_frameParameter_windowTooLarge, "windowLogMax 20: %lld", (long long)value);
	free(back);
	back = NULL;
	CHECK(decompressStream(z, zn, (int64_t)n, 22, 1 << 20, &back, &bn, &value) == ASYNC_DONE
		&& sameBytes(back, bn, in, n), "windowLogMax 22");
	free(back);
	CHECK(zs_decompressor_new(10, 9) == ZS_E_ARGUMENT && zs_decompressor_new(10, 28) == ZS_E_ARGUMENT
		&& zs_decompressor_new(-1, 0) == ZS_E_ARGUMENT, "ranges");
	free(in);
	free(z);
	printf("   (window: windowLogMax refuses a larger window)\n");
}

/* A stream breaks: a wrong pledged size, then later jobs; submit after the
 * end; handles after free */
static void
caseBroken(void)
{
	unsigned char *in = makeData(1, 100000, 3);
	int64_t h, id1, id2, value;
	int state;

	currentCase = "broken";
	h = zs_compressor_new(3, 0, 1, 99999);	/* pledged one byte short */
	id1 = zs_stream_submit(h, in, 60000, 0, 1);
	id2 = zs_stream_submit(h, in + 60000, 40000, 1, 2);
	state = waitJob(id1, &value);
	CHECK(state == ASYNC_DONE, "first job: %d %lld", state, (long long)value);
	state = waitJob(id2, &value);
	CHECK(state == ASYNC_FAILED && value == ZS_E_ZSTD - ZSTD_error_srcSize_wrong, "pledged size: %d %lld", state,
		(long long)value);
	CHECK(zs_stream_submit(h, in, 10, 1, 3) == ZS_E_ENDED, "after the end");
	CHECK(zs_stream_free(h) == 1 && zs_stream_free(h) == ZS_E_NOT_FOUND, "free twice");
	CHECK(zs_stream_submit(h, in, 10, 1, 3) == ZS_E_NOT_FOUND && zs_stream_output_size(h) == ZS_E_NOT_FOUND
		&& zs_stream_take(h, in, 10) == ZS_E_NOT_FOUND, "stale handle");
	CHECK(zs_stream_free(0) == ZS_E_NOT_FOUND && zs_stream_free(12345) == ZS_E_NOT_FOUND
		&& zs_stream_free(((int64_t)1 << 56) | 1) == ZS_E_NOT_FOUND, "not handles");
	/* a failed job breaks the jobs after it: the one queued behind it fails with ZS_E_BROKEN, or,
	   when a worker failed the first before the second submit (it happens under TSan), the
	   submit itself answers ZS_E_BROKEN */
	h = zs_decompressor_new(1000, 0);
	id1 = zs_stream_submit(h, "garbage garbage!", 16, 0, 1);
	id2 = zs_stream_submit(h, "more", 4, 1, 2);
	CHECK(waitJob(id1, &value) == ASYNC_FAILED, "garbage");
	if (id2 > 0) {
		state = waitJob(id2, &value);
		CHECK(state == ASYNC_FAILED && value == ZS_E_BROKEN, "after a failure: %d %lld", state, (long long)value);
	} else
		CHECK(id2 == ZS_E_BROKEN, "a submit after a failure: %lld", (long long)id2);
	CHECK(zs_stream_submit(h, "x", 1, 1, 3) == ZS_E_ENDED || zs_stream_submit(h, "x", 1, 1, 3) == ZS_E_BROKEN, "submit");
	zs_stream_free(h);
	CHECK(zs_stream_submit(zs_compressor_new(3, 0, 0, -1), in, (size_t)ZS_SUBMIT_MAX + 1, 0, 1) == ZS_E_ARGUMENT,
		"more than 1 MiB");
	CHECK(zs_compressor_new(3, (int)zs_max_workers() + 1, 0, -1) == ZS_E_ARGUMENT, "too many workers");
	free(in);
	printf("   (broken: pledged size, garbage, the jobs after, ended, stale handles)\n");
}

/* Cancels: a job cancelled while queued or running breaks the stream */
static void
caseCancel(void)
{
	size_t n = 3 << 20;
	unsigned char *in = makeData(2, n, 11);
	int64_t h = zs_compressor_new(19, 0, 0, -1), ids[3], value;
	int states[3];

	currentCase = "cancel";
	for (int i = 0; i < 3; i++)
		ids[i] = zs_stream_submit(h, in + (size_t)i * (1 << 20), 1 << 20, i == 2, i + 1);
	CHECK(async_cancel(ids[1]) == 1, "cancel the second (queued)");
	for (int i = 0; i < 3; i++)
		states[i] = waitJob(ids[i], &value);
	CHECK(states[0] == ASYNC_DONE && states[1] == ASYNC_CANCELLED && states[2] == ASYNC_FAILED && value == ZS_E_BROKEN,
		"states %d %d %d value %lld", states[0], states[1], states[2], (long long)value);
	CHECK(zs_stream_free(h) == 1, "free");
	free(in);
	printf("   (cancel: the job after a cancelled one fails with ZS_E_BROKEN)\n");
}

/* A 1 GiB bomb: 1 GiB of zeros in a frame of a few KiB stops at the cap */
/* A queued job cancelled, its end delivered and discarded (as AsyncJobs
 * discards a cancelled job at once): the next submit is refused with
 * ZS_E_BROKEN, not accepted to fail one job later (agy's review of
 * workflow 4, A2: trimJobs saw no state for the discarded id) */
static void
caseCancelQueuedDiscarded(void)
{
	size_t n = 1 << 20;
	unsigned char *in = makeData(2, n, 61);
	int64_t h = zs_compressor_new(19, 0, 0, -1), first, second, next;
	int state;

	currentCase = "cancel queued, discarded";
	first = zs_stream_submit(h, in, n, 0, 1);
	second = zs_stream_submit(h, in, n, 0, 2);
	CHECK(first > 0 && second > 0, "two jobs submitted");
	CHECK(async_cancel(second) == 1, "cancel the second (queued)");
	state = waitJob(second, NULL);	/* (its end delivered, then discarded) */
	CHECK(state == ASYNC_CANCELLED, "the second ends cancelled (%d)", state);
	CHECK(async_state(second, NULL, NULL) < 0, "and is discarded");
	next = zs_stream_submit(h, in, 1000, 1, 3);
	CHECK(next == ZS_E_BROKEN, "the submit after it refused with ZS_E_BROKEN (%lld)", (long long)next);
	if (next > 0)
		waitJob(next, NULL);
	waitJob(first, NULL);
	zs_stream_free(h);
	free(in);
	printf("   (cancel queued, discarded: the next submit refused with ZS_E_BROKEN)\n");
}

static void
caseBomb(void)
{
	size_t chunk = 1 << 20, zn = 0, bn = 0;
	unsigned char *zeros = calloc(1, chunk), *z = NULL, *back = NULL;
	int64_t h = zs_compressor_new(1, (int)zs_max_workers(), 1, -1), value, cap = (int64_t)64 << 20;
	int64_t ids[2] = { 0, 0 };
	double t0 = nowMs(), t1;
	int state;

	currentCase = "bomb";
	/* 1024 jobs of 1 MiB, the same zeros each time */
	for (int k = 0; k < 1024; k++) {
		if (ids[k % 2]) {
			CHECK(waitJob(ids[k % 2], NULL) == ASYNC_DONE, "compress job %d", k);
			takeAll(h, &z, &zn);
		}
		ids[k % 2] = zs_stream_submit(h, zeros, chunk, k == 1023, k + 1);
	}
	for (int k = 1024; k < 1026; k++)
		if (ids[k % 2])
			CHECK(waitJob(ids[k % 2], NULL) == ASYNC_DONE, "compress job %d", k);
	takeAll(h, &z, &zn);
	zs_stream_free(h);
	t1 = nowMs();
	CHECK(zn > 0 && zn < (1 << 20), "1 GiB of zeros in %zu bytes", zn);
	state = decompressStream(z, zn, cap, 0, 1 << 20, &back, &bn, &value);
	CHECK(state == ASYNC_FAILED && value == ZS_E_OUTPUT_LIMIT && (int64_t)bn <= cap + 1,
		"bomb: state %d value %lld out %zu", state, (long long)value, bn);
	CHECK(zs_decompress(z, zn, zeros, chunk) == ZS_E_OUTPUT_LIMIT, "sync bomb");
	printf("   (bomb: 1 GiB of zeros = %zu bytes (%.0f ms); stopped after %zu bytes of the 64 MiB cap in %.0f ms)\n", zn,
		t1 - t0, bn, nowMs() - t1);
	free(back);
	free(z);
	free(zeros);
}

/* Waits until nothing is held: the close jobs of the streams freed earlier
 * ran (in slices without threads) and freed their contexts and output */
static void
settle(void)
{
	double deadline = nowMs() + 5000;

	while (zs_testing_held() != 0 && nowMs() < deadline) {
#if ASYNC_THREADS
		sleepMs(1);
#else
		async_run_slice(5000000);
#endif
		drain();
	}
	CHECK(zs_testing_held() == 0, "held after the earlier streams' closes: %lld", (long long)zs_testing_held());
}

/* The budget of held memory: submits refused, steps failed */
static void
caseBudget(void)
{
	unsigned char *in = makeData(1, 1 << 20, 4), *z = NULL;
	size_t zn = 0, n = 10 << 20;
	unsigned char *zeros = calloc(1, n), *frame = malloc(ZSTD_compressBound(n));
	size_t fn = ZSTD_compress(frame, ZSTD_compressBound(n), zeros, n, 1);
	int64_t h, id1, id2, value;
	int state;

	currentCase = "budget";
	settle();
	zs_testing_set_budget((int64_t)3 << 19);	/* 1.5 MiB */
	h = zs_compressor_new(1, 0, 0, -1);
	id1 = zs_stream_submit(h, in, 1 << 20, 0, 1);
	CHECK(id1 > 0, "first MiB");
	id2 = zs_stream_submit(h, in, 1 << 20, 0, 2);
	CHECK(id2 == ZS_E_BUDGET || (id2 > 0 && waitJob(id1, NULL) == ASYNC_DONE), "second MiB: %lld", (long long)id2);
	if (id2 > 0)
		waitJob(id2, NULL);
	else
		waitJob(id1, NULL);
	takeAll(h, &z, &zn);
	zs_stream_free(h);
	/* a decompressor whose output is never taken */
	h = zs_decompressor_new((int64_t)n, 0);
	state = waitJob(zs_stream_submit(h, frame, fn, 1, 3), &value);
	CHECK(state == ASYNC_FAILED && value == ZS_E_BUDGET, "untaken output: %d %lld", state, (long long)value);
	CHECK(zs_stream_output_size(h) <= ((int64_t)3 << 19), "held output %lld", (long long)zs_stream_output_size(h));
	zs_stream_free(h);
	zs_testing_set_budget(ZS_BUDGET);
	free(in);
	free(z);
	free(zeros);
	free(frame);
	printf("   (budget: a submit refused or a step failed past 1.5 MiB)\n");
}

/* The context in the budget: a compressor with zstd workers reserves zstd's
 * estimate when it is made (and is refused past the budget), and a step
 * that fails frees its stream's zstd context and uncounts it (the stream is
 * broken: no step of it runs again) */
static void
caseContextBudget(void)
{
	size_t n = 12 << 20, fn;
	unsigned char *zeros = calloc(1, n), *frame = malloc(ZSTD_compressBound(n)), *out = malloc(n);
	static const unsigned char garbage[64] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	ZSTD_CCtx *cctx = ZSTD_createCCtx();
	int64_t h, base, withContext, afterFailure, value;
	int state;

	/* a window of 8 MiB, which the decompressor must allocate: no content
	   size in the frame (a single-segment frame needs no window) */
	ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, 1);
	ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, 23);
	ZSTD_CCtx_setParameter(cctx, ZSTD_c_contentSizeFlag, 0);
	fn = ZSTD_compress2(cctx, frame, ZSTD_compressBound(n), zeros, n);
	ZSTD_freeCCtx(cctx);
	CHECK(!ZSTD_isError(fn), "the frame: %s", ZSTD_getErrorName(fn));

	currentCase = "context budget";
	settle();
	base = zs_testing_held();
	if (zs_max_workers() > 0) {
		/* the budget cannot hold it: made, holding nothing, and its first
		   step fails with ZS_E_BUDGET before zstd allocates (a refusal of
		   the budget is a job's failure, -2002, as the image expects) */
		zs_testing_set_budget((int64_t)4 << 20);
		h = zs_compressor_new(19, 1, 0, -1);
		CHECK(h > 0 && zs_testing_held() == base, "a level-19 compressor with a worker under a budget of 4 MiB is made, holding nothing: %lld, %lld held",
			(long long)h, (long long)(zs_testing_held() - base));
		if (h > 0) {
			state = waitJob(zs_stream_submit(h, zeros, 1 << 20, 1, 1), &value);
			CHECK(state == ASYNC_FAILED && value == ZS_E_BUDGET, "its first step: %d %lld", state, (long long)value);
			zs_stream_free(h);
			settle();
		}
		/* made under that budget, then the budget raised: its first step
		   reserves the estimate and goes on */
		h = zs_compressor_new(19, 1, 0, -1);
		zs_testing_set_budget(ZS_BUDGET);
		if (h > 0) {
			state = waitJob(zs_stream_submit(h, zeros, 1 << 20, 1, 1), &value);
			CHECK(state == ASYNC_DONE && zs_testing_held() - base >= (int64_t)ZSTD_estimateCStreamSize(19) * 2,
				"its first step under the raised budget: %d %lld, %lld held", state, (long long)value, (long long)(zs_testing_held() - base));
			zs_stream_free(h);
			settle();
		}
		else
			CHECK(0, "a level-19 compressor with a worker under a budget of 4 MiB: %lld", (long long)h);
		if (zs_max_workers() >= 2) {
			/* the estimate is zstd's for the pledged size: level 22 with 2
			   workers for 300 KiB holds some 31 MB (2.6 GB for any size, past
			   the budget), and compresses */
			size_t m = 300 << 10, zm;
			unsigned char *in = makeData(1, m, 22), *z = malloc(ZSTD_compressBound(m)), *back = malloc(m);
			int64_t estimate = (int64_t)ZSTD_estimateCStreamSize_usingCParams(ZSTD_getCParams(22, m, 0)) * 3;

			h = zs_compressor_new(22, 2, 1, (int64_t)m);
			CHECK(h > 0 && zs_testing_held() - base == estimate,
				"a level-22 compressor with 2 workers pledged 300 KiB: %lld, %lld held, zstd's estimate %lld (%lld for any size)",
				(long long)h, (long long)(zs_testing_held() - base), (long long)estimate, (long long)ZSTD_estimateCStreamSize(22) * 3);
			if (h > 0) {
				state = waitJob(zs_stream_submit(h, in, m, 1, 1), &value);
				zm = (size_t)zs_stream_take(h, z, ZSTD_compressBound(m));
				CHECK(state == ASYNC_DONE && ZSTD_decompress(back, m, z, zm) == m && memcmp(back, in, m) == 0,
					"its frame: %d %lld, %zu bytes", state, (long long)value, zm);
				zs_stream_free(h);
				settle();
			}
			free(in);
			free(z);
			free(back);
		}
		h = zs_compressor_new(3, 1, 0, -1);
		CHECK(h > 0 && zs_testing_held() - base >= (int64_t)ZSTD_estimateCStreamSize(3) * 2,
			"a compressor with a worker reserves its estimate at once: %lld held", (long long)(zs_testing_held() - base));
		if (h > 0)
			zs_stream_free(h);
		settle();
	}
	/* a decompressor: a frame of 12 MiB with a window of 8 MiB, then garbage */
	h = zs_decompressor_new((int64_t)n * 2, 0);
	state = waitJob(zs_stream_submit(h, frame, fn, 0, 1), &value);
	CHECK(state == ASYNC_DONE, "the frame: %d %lld", state, (long long)value);
	CHECK(zs_stream_take(h, out, n) == (int64_t)n, "its output");
	withContext = zs_testing_held() - base;
	CHECK(withContext >= (int64_t)8 << 20, "the context counted: %lld", (long long)withContext);
	state = waitJob(zs_stream_submit(h, garbage, sizeof garbage, 1, 2), &value);
	CHECK(state == ASYNC_FAILED, "garbage: %d %lld", state, (long long)value);
	afterFailure = zs_testing_held() - base;
	/* (what stays is the chunk the failed step was filling: freed at the close) */
	CHECK(afterFailure + ((int64_t)6 << 20) <= withContext, "the failed step freed the context: %lld held, %lld before",
		(long long)afterFailure, (long long)withContext);
	zs_stream_free(h);
	settle();
	CHECK(zs_testing_held() == base, "all given back: %lld", (long long)(zs_testing_held() - base));
	free(zeros);
	free(frame);
	free(out);
	printf("   (context budget: %lld bytes of context counted, %lld after the failed step)\n",
		(long long)withContext, (long long)afterFailure);
}

/* Takes in small pieces give the same bytes */
static void
caseTake(void)
{
	size_t n = 2 << 20;
	unsigned char *in = makeData(1, n, 21), *z = NULL, *back = malloc(n), piece[1000];
	size_t zn = 0, got = 0;
	int64_t value, h, id, k;

	currentCase = "take";
	compressStream(in, n, 3, 0, 1, -1, 1 << 20, &z, &zn, &value);
	h = zs_decompressor_new((int64_t)n, 0);
	id = zs_stream_submit(h, z, zn, 1, 1);
	CHECK(waitJob(id, &value) == ASYNC_DONE && value == (int64_t)n, "job: %lld, %zu compressed", (long long)value, zn);
	CHECK(zs_stream_output_size(h) == (int64_t)n, "output size");
	while ((k = zs_stream_take(h, piece, (size_t)(1 + got % 997))) > 0) {
		memcpy(back + got, piece, (size_t)k);
		got += (size_t)k;
	}
	CHECK(k == 0 && got == n && memcmp(back, in, n) == 0 && zs_stream_output_size(h) == 0, "pieces");
	CHECK(zs_stream_take(h, piece, 0) == 0, "take 0");
	zs_stream_free(h);
	free(in);
	free(z);
	free(back);
	printf("   (take: %zu bytes in pieces of 1 to 997)\n", n);
}

/* Freeing a stream whose jobs run (with zstd workers) does not wait for them */
static void
caseFreeRunning(void)
{
	size_t n = 1 << 20;
	unsigned char *in = makeData(2, n, 31);
	int64_t h = zs_compressor_new(19, (int)zs_max_workers(), 0, -1), ids[8];
	double t0, worst = 0;

	currentCase = "free running";
	for (int i = 0; i < 8; i++)
		ids[i] = zs_stream_submit(h, in, n, i == 7, i + 1);
	sleepMs(30);
	t0 = nowMs();
	CHECK(zs_stream_free(h) == 1, "free");
	worst = nowMs() - t0;
	CHECK(worst < 20, "zs_stream_free took %.2f ms", worst);
	for (int i = 0; i < 8; i++) {
		int state = waitJob(ids[i], NULL);

		CHECK(state == ASYNC_CANCELLED || state == ASYNC_FAILED || state == ASYNC_DONE, "state %d", state);
	}
	printf("   (free running: zs_stream_free of a level-19 stream with %lld workers took %.2f ms)\n",
		(long long)zs_max_workers(), worst);
	free(in);
}

#if !ASYNC_THREADS
/* The slice runner: no slice much longer than its budget */
static void
caseSlices(void)
{
	size_t n = 64 << 20;
	unsigned char *zeros = calloc(1, n), *frame = malloc(ZSTD_compressBound(n));
	size_t fn = ZSTD_compress(frame, ZSTD_compressBound(n), zeros, n, 1);
	int64_t h = zs_decompressor_new((int64_t)n, 0), id, kept = 0;
	double worst = 0;
	int slices = 0;

	currentCase = "slices";
	id = zs_stream_submit(h, frame, fn, 1, 1);
	while (async_state(id, NULL, NULL) < ASYNC_DONE) {
		double t0 = nowMs(), t;
		unsigned char *drop = malloc(1 << 20);
		int64_t k;

		async_run_slice(5000000);	/* 5 ms */
		t = nowMs() - t0;
		if (t > worst)
			worst = t;
		slices++;
		while ((k = zs_stream_take(h, drop, 1 << 20)) > 0)
			kept += k;
		free(drop);
	}
	CHECK(waitJob(id, NULL) == ASYNC_DONE, "done");
	{
		unsigned char *drop = malloc(1 << 20);
		int64_t k;

		while ((k = zs_stream_take(h, drop, 1 << 20)) > 0)
			kept += k;
		free(drop);
	}
	CHECK(kept == (int64_t)n, "all output: %lld", (long long)kept);
	CHECK(worst < 5 + 20, "worst slice %.1f ms", worst);
	printf("   (slices: 64 MiB of zeros decompressed in %d slices of 5 ms, the longest %.1f ms)\n", slices, worst);
	zs_stream_free(h);
	free(zeros);
	free(frame);
}
#endif

#if HAVE_TASKS && ASYNC_THREADS
/* zs_shutdown with workers running: zstd's threads are joined */
static void
caseShutdownThreads(void)
{
	size_t n = 1 << 20;
	unsigned char *in = makeData(2, n, 41);
	int before, during, after, mainNamed;
	int64_t h;

	currentCase = "shutdown threads";
	stop();
	prctl(PR_SET_NAME, "zstest-vm");
	before = countTasks(NULL);
	mainNamed = countTasks("zstest-vm");
	start();
	h = zs_compressor_new(19, 4 <= zs_max_workers() ? 4 : (int)zs_max_workers(), 0, -1);
	for (int i = 0; i < 6; i++)
		zs_stream_submit(h, in, n, i == 5, i + 1);
	sleepMs(100);
	during = countTasks("zstest-vm");
	stop();
	after = countTasks("zstest-vm");
	CHECK(during > mainNamed && after == mainNamed, "threads named like the VM thread: %d before, %d during, %d after",
		mainNamed, during, after);
	printf("   (shutdown threads: %d threads before, %d named like the VM thread during (zstd's), %d after zs_shutdown; %d pharo-async)\n",
		before, during, after, countTasks("pharo-async-0") + countTasks("pharo-async-1") + countTasks("pharo-async-2")
		+ countTasks("pharo-async-3"));
	start();
	free(in);
}
#endif

/* zs_init again after zs_shutdown in the same process, as the builtin plugin
   of the WebAssembly VMs after unloadModule: (its statics survive): a handle
   of the earlier load stays stale, and the first new stream, in the same
   slot, gets another handle */
static void
caseReinit(void)
{
	int64_t h1, h2;

	currentCase = "reinit";
	/* h1 the first stream of a load, so that h2, the first of the next, takes its slot */
	stop();
	start();
	h1 = zs_decompressor_new(1000, 0);
	CHECK(h1 > 0, "a decompressor: %lld", (long long)h1);
	stop();
	start();
	h2 = zs_compressor_new(3, 0, 1, -1);
	CHECK(h2 > 0 && h2 != h1, "the new stream got the handle of the earlier load: %lld", (long long)h2);
	CHECK(zs_stream_output_size(h1) == ZS_E_NOT_FOUND, "the earlier handle: %lld", (long long)zs_stream_output_size(h1));
	CHECK(zs_stream_submit(h1, "hello hello hello", 17, 1, 1) == ZS_E_NOT_FOUND, "a submit to the earlier handle");
	CHECK(zs_stream_output_size(h2) == 0, "the new stream: %lld", (long long)zs_stream_output_size(h2));
	CHECK(zs_stream_free(h2) == 1, "free the new stream");
}

#if ASYNC_THREADS
/* A cancel that a running compression step sees breaks the stream: the next
 * submit is refused at once (it was accepted, and failed one job late) */
static void
caseCancelRunning(void)
{
	size_t n = 1 << 20;
	unsigned char *in = makeData(2, n, 51);
	int refused = 0;

	currentCase = "cancel running";
	for (int round = 0; round < 10; round++) {
		int64_t h = zs_compressor_new(19, 0, 0, -1), id, next;
		double deadline = nowMs() + 5000;

		id = zs_stream_submit(h, in, n, 0, 1);
		while (async_state(id, NULL, NULL) != ASYNC_RUNNING && nowMs() < deadline)
			sleepMs(1);
		sleepMs(3);
		async_cancel(id);
		CHECK(waitJob(id, NULL) == ASYNC_CANCELLED, "the job ends cancelled");
		next = zs_stream_submit(h, in, 1000, 1, 2);
		if (next == ZS_E_BROKEN)
			refused++;
		else if (next > 0)
			waitJob(next, NULL);
		zs_stream_free(h);
	}
	CHECK(refused == 10, "the submit after the cancelled job refused with ZS_E_BROKEN in %d of 10 rounds", refused);
	free(in);
	printf("   (cancel running: the submit after a job cancelled while it ran refused in %d of 10 rounds)\n", refused);
}
#endif

/* The close job frees the output nobody took: nothing is held once it ran,
 * without another call of the engine (which discards it) */
static void
caseCloseFreesOutput(void)
{
	size_t n = 8 << 20;
	unsigned char *zeros = calloc(1, n), *frame = malloc(ZSTD_compressBound(n));
	size_t fn = ZSTD_compress(frame, ZSTD_compressBound(n), zeros, n, 1);
	int64_t h, value, context;

	currentCase = "close frees output";
	settle();
	h = zs_decompressor_new((int64_t)n, 0);
	CHECK(waitJob(zs_stream_submit(h, frame, fn, 1, 1), &value) == ASYNC_DONE && value == (int64_t)n, "decompressed");
	/* the decompression context counts too: as large as the same streaming
	   decompression makes it here */
	{
		ZSTD_DCtx *d = ZSTD_createDCtx();
		unsigned char *out = malloc(1 << 20);
		ZSTD_inBuffer zin = { frame, fn, 0 };
		size_t r;

		do {
			ZSTD_outBuffer zout = { out, 1 << 20, 0 };

			r = ZSTD_decompressStream(d, &zout, &zin);
		} while (!ZSTD_isError(r) && r != 0);
		context = (int64_t)ZSTD_sizeof_DCtx(d);
		ZSTD_freeDCtx(d);
		free(out);
	}
	CHECK(zs_testing_held() >= zs_stream_output_size(h) + context && context > 0,
		"held %lld: the output %lld and the context %lld", (long long)zs_testing_held(),
		(long long)zs_stream_output_size(h), (long long)context);
	CHECK(zs_stream_free(h) == 1, "free");
	settle();
	free(zeros);
	free(frame);
	printf("   (close frees output: 8 MiB never taken and a context of %lld bytes counted, nothing held once the close job ran)\n",
		(long long)context);
}

static int
fillerStep(void *data, const AsyncStepContext *ctx)
{
	(void)data;
	(void)ctx;
	return ASYNC_STEP_DONE;
}

static const AsyncJobKind fillerKind = { "enginetest.filler", fillerStep, NULL };

/* A stream freed while the VM holds ASYNC_MAX_JOBS jobs gets no close job:
 * the next call that sweeps submits it again, and it runs */
static void
caseOrphanRetried(void)
{
	size_t n = 4 << 20;
	unsigned char *zeros = calloc(1, n), *frame = malloc(ZSTD_compressBound(n));
	size_t fn = ZSTD_compress(frame, ZSTD_compressBound(n), zeros, n, 1);
	int64_t *fillers = malloc(ASYNC_MAX_JOBS * sizeof *fillers), h, id, other;
	int count = 0;

	currentCase = "orphan retried";
	settle();
	h = zs_decompressor_new((int64_t)n, 0);
	CHECK(waitJob(zs_stream_submit(h, frame, fn, 1, 1), NULL) == ASYNC_DONE, "decompressed");
	/* every slot of the core's table taken */
	while (count < ASYNC_MAX_JOBS && (id = async_submit(owner, &fillerKind, NULL, 7, 0)) > 0)
		fillers[count++] = id;
	CHECK(async_submit(owner, &fillerKind, NULL, 7, 0) == ASYNC_E_LIMIT, "the table is full after %d jobs", count);
	CHECK(zs_stream_free(h) == 1, "free");
	for (int i = 0; i < count; i++)
		async_discard(fillers[i]);
#if !ASYNC_THREADS
	async_run_slice(1000000000);
#endif
	drain();
	CHECK(zs_testing_held() >= (int64_t)n, "the orphan's output is held: %lld", (long long)zs_testing_held());
	/* a call that sweeps */
	other = zs_decompressor_new(1000, 0);
	CHECK(other > 0 && zs_stream_free(other) == 1, "another stream");
	settle();
	free(fillers);
	free(zeros);
	free(frame);
	printf("   (orphan retried: a stream freed with %d jobs in the table, closed at the next call)\n", count);
}

static int
unit(void)
{
	double t0 = nowMs();

	start();
	caseErrors();
	caseSync();
	caseStreams();
	caseFrames();
	caseWindow();
	caseBroken();
	caseCancel();
	caseCancelQueuedDiscarded();
	caseBomb();
	caseBudget();
	caseContextBudget();
	caseTake();
	caseFreeRunning();
#if ASYNC_THREADS
	caseCancelRunning();
#endif
	caseCloseFreesOutput();
	caseOrphanRetried();
	caseReinit();
#if !ASYNC_THREADS
	caseSlices();
#endif
#if HAVE_TASKS && ASYNC_THREADS
	caseShutdownThreads();
#endif
	stop();
	printf("   (%s, %.0f ms)\n", ASYNC_THREADS ? "pool" : "slices", nowMs() - t0);
	return 0;
}


/*** The differential tests against the zstd CLI ***/

#ifndef __EMSCRIPTEN__
static int
writeFile(const char *path, const unsigned char *p, size_t n)
{
	FILE *f = fopen(path, "wb");
	int ok = f && fwrite(p, 1, n, f) == n;

	if (f)
		fclose(f);
	return ok;
}

static unsigned char *
readFile(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	unsigned char *p = NULL;
	long size;

	*n = 0;
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	p = malloc((size_t)size + 1);
	if (p && fread(p, 1, (size_t)size, f) == (size_t)size)
		*n = (size_t)size;
	fclose(f);
	return p;
}

static int
run(const char *command)
{
	int rc = system(command);

	CHECK(rc == 0, "%s: %d", command, rc);
	return rc == 0;
}

static int
differential(const char *cli, const char *dir)
{
	static const size_t sizes[] = { 0, 1, 5000, 1 << 20, (5 << 20) + 3 };
	static const int levels[] = { 1, 3, 9, 19 };
	char in[600], z[600], out[600], cmd[2400];
	int pairs = 0, maxWorkers;

	start();
	maxWorkers = (int)zs_max_workers();
	snprintf(in, sizeof in, "%s/in", dir);
	snprintf(z, sizeof z, "%s/in.zst", dir);
	snprintf(out, sizeof out, "%s/out", dir);
	for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
		for (int kind = 0; kind < 3; kind++) {
			size_t n = sizes[s], zn, bn, rn;
			unsigned char *data = makeData(kind, n, 1000 + s * 7 + (size_t)kind), *zz = NULL, *back, *read;
			int64_t value;

			if (!writeFile(in, data, n))
				CHECK(0, "write %s", in);
			for (size_t l = 0; l < sizeof levels / sizeof levels[0]; l++)
				for (int w = 0; w <= (maxWorkers > 0 ? 1 : 0); w++) {
					int workers = w ? maxWorkers : 0;

					if (levels[l] == 19 && n > (1 << 20))
						continue;
					currentCase = "engine -> CLI";
					zz = NULL;
					CHECK(compressStream(data, n, levels[l], workers, (int)(l & 1), -1, 300000, &zz, &zn, &value) == ASYNC_DONE,
						"compress");
					writeFile(z, zz, zn);
					snprintf(cmd, sizeof cmd, "'%s' -q -d -f -c '%s' > '%s'", cli, z, out);
					if (run(cmd)) {
						read = readFile(out, &rn);
						CHECK(sameBytes(read, rn, data, n), "the CLI decodes the engine's frame: %zu bytes kind %d level %d workers %d",
							n, kind, levels[l], workers);
						free(read);
					}
					free(zz);
					currentCase = "CLI -> engine";
					snprintf(cmd, sizeof cmd, "'%s' -q -f -%d %s%.0d %s -c '%s' > '%s'", cli, levels[l],
						workers ? "-T" : "--single-thread", workers, (l & 1) ? "--no-check" : "--check", in, z);
					if (run(cmd)) {
						zz = readFile(z, &zn);
						back = NULL;
						CHECK(decompressStream(zz, zn, (int64_t)n, 0, 123457, &back, &bn, &value) == ASYNC_DONE
							&& sameBytes(back, bn, data, n), "the engine decodes the CLI's frame: %zu bytes kind %d level %d -T%d",
							n, kind, levels[l], workers);
						if (zn <= (size_t)ZS_SYNC_MAX) {
							unsigned char *sync = malloc(n + 1);

							CHECK(zs_decompress(zz, zn, sync, n) == (int64_t)n && sameBytes(sync, n, data, n), "sync");
							free(sync);
						}
						free(back);
						free(zz);
					}
					pairs++;
				}
			/* the CLI's streamed frame (no content size: from a pipe), and --long=27 */
			currentCase = "CLI pipe -> engine";
			snprintf(cmd, sizeof cmd, "cat '%s' | '%s' -q -3 -c --long=27 > '%s'", in, cli, z);
			if (run(cmd)) {
				zz = readFile(z, &zn);
				back = NULL;
				CHECK(zs_content_size(zz, zn) == (n ? -1 : 0) || zs_content_size(zz, zn) == (int64_t)n, "content size %lld",
					(long long)zs_content_size(zz, zn));
				CHECK(decompressStream(zz, zn, (int64_t)n, 0, 65536, &back, &bn, &value) == ASYNC_DONE
					&& sameBytes(back, bn, data, n), "pipe --long=27: %zu bytes kind %d", n, kind);
				free(back);
				free(zz);
			}
			free(data);
		}
	/* a window of 2^28 is above windowLogMax 27: refused, as the CLI refuses it without --memory */
	currentCase = "CLI --long=28";
	{
		size_t n = 3 << 20, zn, bn;
		unsigned char *data = makeData(2, n, 5), *zz, *back = NULL;
		int64_t value;

		writeFile(in, data, n);
		/* from a pipe: the CLI does not know the size, so it keeps the window of 2^28 */
		snprintf(cmd, sizeof cmd, "cat '%s' | '%s' -q -3 --long=28 -c > '%s'", in, cli, z);
		if (run(cmd)) {
			zz = readFile(z, &zn);
			CHECK(decompressStream(zz, zn, (int64_t)n, 0, 1 << 20, &back, &bn, &value) == ASYNC_FAILED
				&& value == ZS_E_ZSTD - ZSTD_error_frameParameter_windowTooLarge, "window 2^28 refused: %lld", (long long)value);
			free(zz);
			free(back);
		}
		free(data);
	}
	stop();
	printf("   (differential: %d level/worker/size/kind pairs both ways, pipes with --long=27, --long=28 refused)\n", pairs);
	return 0;
}
#endif

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc >= 2 && strcmp(argv[1], "unit") == 0)
		unit();
#ifndef __EMSCRIPTEN__
	else if (argc >= 4 && strcmp(argv[1], "differential") == 0)
		differential(argv[2], argv[3]);
#endif
	else {
		fprintf(stderr, "usage: enginetest unit | differential CLI DIR\n");
		return 2;
	}
	printf("enginetest: %ld checks, %ld failed\n", checks, failures);
	return failures ? 1 : 0;
}
