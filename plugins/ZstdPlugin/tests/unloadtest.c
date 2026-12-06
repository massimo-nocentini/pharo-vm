/* unloadtest.c -- an unload of the ZstdPlugin's engine while zstd's workers
 * compress (critique finding 15): run by tests/run-c-tests.sh (lane
 * zstd-unload, Linux).
 *
 *   unloadtest LIB [keep-pool]
 *
 * LIB is the engine and zstd linked into a shared library (zstd hidden, as
 * in the plugin; the zs_* functions exported for dlsym); this program has
 * the asynchronous jobs of the VM core (sqAsyncJobs.c, -rdynamic), plays the
 * VM thread (named zsunload-vm: the threads it creates inherit the name,
 * zstd's included) and does what an unload of the plugin does: dlopen, a
 * level-19 compressor with 4 zstd workers (or min(4, CPUs)) fed 6 MiB as 6
 * jobs, then, while they run, async_owner_shutdown and zs_shutdown (the
 * plugin's shutdownModule), dlclose.  The library must then be unmapped
 * (not in /proc/self/maps), the threads named zsunload-vm back to the one
 * before the load (zstd's threads joined, no thread left in the unmapped
 * code), the pool threads of the core (pharo-async-N) still there, and the
 * process alive 300 ms later.  With keep-pool (a mutant: zs_shutdown is
 * not called) the check of the threads must fail.
 */

#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>

#include "pharovm/asyncJobs.h"

intptr_t signalSemaphoreWithIndex(intptr_t index);
intptr_t
signalSemaphoreWithIndex(intptr_t index)
{
	(void)index;
	return 1;
}

static int
countTasks(const char *prefix)
{
	DIR *dir = opendir("/proc/self/task");
	struct dirent *entry;
	int n = 0;

	while (dir && (entry = readdir(dir))) {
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
		if (strncmp(comm, prefix, strlen(prefix)) == 0)
			n++;
	}
	if (dir)
		closedir(dir);
	return n;
}

static int
mapped(const char *path)
{
	FILE *f = fopen("/proc/self/maps", "r");
	char line[4096];
	const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	int found = 0;

	while (f && fgets(line, sizeof line, f))
		if (strstr(line, base))
			found = 1;
	if (f)
		fclose(f);
	return found;
}

static void
sleepMs(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

int
main(int argc, char **argv)
{
	void *lib;
	int (*init)(AsyncOwner *);
	void (*shutdown)(void);
	int64_t (*compressorNew)(int, int, int, int64_t);
	int64_t (*submit)(int64_t, const void *, size_t, int, int64_t);
	int64_t (*maxWorkers)(void);
	AsyncOwner *owner;
	unsigned char *in;
	int64_t h;
	int before, during, after, asyncDuring, asyncAfter, workers, keepPool = argc > 2 && strcmp(argv[2], "keep-pool") == 0;
	int64_t t0, t1;
	uint64_t x = 88172645463325252ULL;

	if (argc < 2) {
		fprintf(stderr, "usage: unloadtest LIB [keep-pool]\n");
		return 2;
	}
	prctl(PR_SET_NAME, "zsunload-vm");
	before = countTasks("zsunload-vm");
	in = malloc(1 << 20);
	for (int i = 0; i < 1 << 20; i++) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		in[i] = (unsigned char)(i % 3 ? x >> 32 : 'a' + i % 7);
	}
	if (!(lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL))) {
		printf("unloadtest: FAILED: dlopen %s: %s\n", argv[1], dlerror());
		return 1;
	}
	init = (int (*)(AsyncOwner *))dlsym(lib, "zs_init");
	shutdown = (void (*)(void))dlsym(lib, "zs_shutdown");
	compressorNew = (int64_t (*)(int, int, int, int64_t))dlsym(lib, "zs_compressor_new");
	submit = (int64_t (*)(int64_t, const void *, size_t, int, int64_t))dlsym(lib, "zs_stream_submit");
	maxWorkers = (int64_t (*)(void))dlsym(lib, "zs_max_workers");
	if (!init || !shutdown || !compressorNew || !submit || !maxWorkers || dlsym(lib, "ZSTD_compress")) {
		printf("unloadtest: FAILED: the library's symbols (zs_* missing, or a ZSTD_ symbol visible)\n");
		return 1;
	}
	owner = async_owner_new("ZstdPlugin");
	init(owner);
	workers = maxWorkers() < 4 ? (int)maxWorkers() : 4;
	h = compressorNew(19, workers, 1, -1);
	for (int i = 0; i < 6; i++)
		if (submit(h, in, 1 << 20, i == 5, i + 1) <= 0) {
			printf("unloadtest: FAILED: submit %d\n", i);
			return 1;
		}
	sleepMs(300);
	during = countTasks("zsunload-vm");
	asyncDuring = countTasks("pharo-async-");
	t0 = async_now_ns();
	async_owner_shutdown(owner);
	if (!keepPool)
		shutdown();
	t1 = async_now_ns();
	dlclose(lib);
	sleepMs(300);
	after = countTasks("zsunload-vm");
	asyncAfter = countTasks("pharo-async-");
	printf("   (unload: workers %d; threads named zsunload-vm: %d before the load, %d while zstd compresses, %d after the unload;"
		" pharo-async-*: %d, then %d; the shutdown took %.1f ms; the library is %s)\n", workers, before, during, after,
		asyncDuring, asyncAfter, (double)(t1 - t0) / 1e6, mapped(argv[1]) ? "STILL MAPPED" : "unmapped");
	if (workers > 0 && during <= before) {
		printf("unloadtest: FAILED: no zstd thread while compressing\n");
		return 1;
	}
	if (after != before || mapped(argv[1]) || asyncAfter < 1 || asyncAfter != asyncDuring) {
		printf("unloadtest: FAILED: threads or mapping after the unload\n");
		return 1;
	}
	printf("unloadtest: ok\n");
	free(in);
	return 0;
}
