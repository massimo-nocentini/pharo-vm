/* fuzz_engine.c -- libFuzzer target of the ZstdPlugin's engine
 * (src/engine/zsEngine.c) on the slice runner of the asynchronous jobs
 * (src/common/sqAsyncJobs.c with ASYNC_THREADS 0: deterministic); run by
 * tests/run-c-tests.sh (lane zstd-fuzz) under ASan and UBSan.
 *
 * The first three bytes choose what to do with the rest, the input:
 *   mode 0  decompress it: as a stream in jobs of a chunk size and with a
 *           cap taken from the bytes, and in one synchronous call into a
 *           destination of the cap; when both succeed their outputs are
 *           equal, and the synchronous call succeeds whenever the stream
 *           does (the stream refuses windows above 2^27, which the one-shot
 *           call does not need)
 *   mode 1  compress it as a stream (a level from -3 to 22, chunks, with or
 *           without a checksum), then decompress that as a stream and
 *           synchronously: both equal the input
 *   mode 2  as mode 0, then free the stream halfway (a job pending or not),
 *           and take what was made
 * Any crash, leak, sanitizer report or broken invariant (abort) fails.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pharovm/asyncJobs.h"
#include "zsEngine.h"

#include "zstd.h"
#include "zstd_errors.h"

intptr_t signalSemaphoreWithIndex(intptr_t index);
intptr_t
signalSemaphoreWithIndex(intptr_t index)
{
	(void)index;
	return 1;
}

static AsyncOwner *owner;

static int
waitJob(int64_t id, int64_t *value)
{
	int state;

	int64_t records[3 * 16];

	while ((state = async_state(id, value, NULL)) >= 0 && state < ASYNC_DONE)
		async_run_slice(50000000);
	async_discard(id);
	/* as the image's dispatcher: a slot is free once its record left the ring */
	while (async_next_finished(records, 16) > 0)
		;
	return state;
}

/* The stream fed in jobs of chunk bytes (each waited for); the output in
 * *out; answers the last state and *value */
static int
feed(int64_t h, const uint8_t *in, size_t size, size_t chunk, uint8_t **out, size_t *outSize, int64_t *value, int stopAt)
{
	size_t pos = 0;
	int state = ASYNC_DONE, end, k = 0;

	*out = NULL;
	*outSize = 0;
	do {
		size_t n = size - pos < chunk ? size - pos : chunk;
		int64_t id, have;

		end = pos + n == size;
		if (stopAt && k == stopAt) {
			/* leave a job pending and free the stream under it */
			zs_stream_submit(h, in + pos, n, end, 7);
			return -2;
		}
		id = zs_stream_submit(h, in + pos, n, end, 1 + k);
		if (id <= 0) {
			*value = id;
			return -1;
		}
		state = waitJob(id, value);
		have = zs_stream_output_size(h);
		if (have > 0) {
			*out = realloc(*out, *outSize + (size_t)have);
			if (zs_stream_take(h, *out + *outSize, (size_t)have) != have)
				abort();
			*outSize += (size_t)have;
		}
		pos += n;
		k++;
	} while (!end && state == ASYNC_DONE);
	return state;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	uint8_t mode, b1, b2;
	size_t chunk, outSize = 0, cap;
	uint8_t *out = NULL;
	int64_t h, value = 0;
	int state;

	if (!owner) {
		owner = async_owner_new("fuzz");
		zs_init(owner);
	}
	if (size < 3)
		return 0;
	mode = data[0] % 3;
	b1 = data[1];
	b2 = data[2];
	data += 3;
	size -= 3;
	chunk = 1 + ((size_t)b1 * 131 + b2) % (size + 1);
	cap = ((size_t)b2 << 12) | b1;		/* 0 .. 1 MiB */
	if (mode == 0 || mode == 2) {
		uint8_t *sync = malloc(cap + 1);
		int64_t n = zs_decompress(data, size, sync, cap);

		h = zs_decompressor_new((int64_t)cap, 0);
		state = feed(h, data, size, chunk, &out, &outSize, &value, mode == 2 ? 2 : 0);
		if (state == ASYNC_DONE) {
			if (n < 0 || (size_t)n != outSize || (outSize && memcmp(sync, out, outSize) != 0))
				abort();	/* the stream succeeded: so must the one-shot call, with the same bytes */
		} else if (state == ASYNC_FAILED && n >= 0 && value != ZS_E_ZSTD - ZSTD_error_frameParameter_windowTooLarge)
			abort();	/* the one-shot call succeeded: so must the stream, but for a window above 2^27 */
		if (outSize > cap + 1)
			abort();	/* never past the cap by more than the byte that detects it */
		zs_stream_free(h);
		free(sync);
	} else {
		int level = b1 % 26 - 3;
		size_t zn = 0, bn = 0;
		uint8_t *z = NULL, *back = NULL, *sync;

		h = zs_compressor_new(level, 0, b2 & 1, (b2 & 2) ? (int64_t)size : -1);
		state = feed(h, data, size, chunk, &z, &zn, &value, 0);
		zs_stream_free(h);
		if (state != ASYNC_DONE)
			abort();
		h = zs_decompressor_new((int64_t)size, 0);
		state = feed(h, z, zn, 1 + b2 % 97, &back, &bn, &value, 0);
		zs_stream_free(h);
		if (state != ASYNC_DONE || bn != size || (size && memcmp(back, data, size) != 0))
			abort();
		sync = malloc(size + 1);
		if (zs_decompress(z, zn, sync, size) != (int64_t)size || (size && memcmp(sync, data, size) != 0))
			abort();
		free(sync);
		free(z);
		free(back);
	}
	free(out);
	/* the close jobs: discarded at the next free, so run their slices now */
	async_run_slice(50000000);
	{
		int64_t records[3 * 16];

		while (async_next_finished(records, 16) > 0)
			;
	}
	return 0;
}
