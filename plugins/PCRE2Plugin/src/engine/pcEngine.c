/* pcEngine.c -- the width-independent part of the PCRE2Plugin's engine: the
 * module's life cycle (pc_init, pc_shutdown) and what primitiveInfo answers
 * (pc_info).  It includes pcre2.h with PCRE2_CODE_UNIT_WIDTH 0, so it names
 * every PCRE2 function with its width suffix (_8 or _32).
 *
 * The JIT state is decided once per load, in pc_init:
 *   - PC_JIT_NOT_BUILT when the libraries have no JIT (PCRE2_CONFIG_JIT
 *     answers 0: Emscripten, or PCRE2_PLUGIN_JIT OFF); the probe below is
 *     then never called (it would answer PCRE2_ERROR_JIT_UNSUPPORTED);
 *   - PC_JIT_DISABLED when the environment variable PHARO_PCRE2_NO_JIT is
 *     set to anything but "" or "0": no executable memory is touched;
 *   - else the probe pcre2_jit_compile_8(NULL, PCRE2_JIT_TEST_ALLOC), which
 *     maps and unmaps 32 bytes of executable memory once per process:
 *     0 gives PC_JIT_WORKS, any error PC_JIT_NO_MEMORY.  The unused
 *     executable memory is released at once, then (macOS arm64) the thread
 *     is put back in executable mode for the Cogit.
 */

#ifndef PCRE2_CODE_UNIT_WIDTH
# define PCRE2_CODE_UNIT_WIDTH 0
#endif
#ifndef PCRE2_STATIC
# define PCRE2_STATIC	/* never dllimport: the libraries are linked in statically */
#endif

#include <stdlib.h>
#include <string.h>

#include "pcre2.h"
#include "pcPrivate.h"

#ifndef PHARO_PCRE2_VERSION	/* cmake/plugins.cmake gives the pin */
# define PHARO_PCRE2_VERSION "10.49"
#endif

static int initialised;
static uint64_t loadSeed;
static uint32_t jitState;
static uint64_t compiledBudget = PC_COMPILED_BUDGET;
static uint64_t transientBudget = PC_TRANSIENT_BUDGET;
static char pcre2Version[32];
static char jitTarget[96];
static char unicodeVersion[32];
static uint32_t linkSize;

/* A string of PCRE2_CONFIG_* into buf, or "" */
static void
configString(uint32_t what, char *buf, size_t cap)
{
	int needed = pcre2_config_8(what, NULL);

	buf[0] = 0;
	if (needed > 0 && (size_t)needed <= cap && pcre2_config_8(what, buf) > 0) {
		buf[cap - 1] = 0;
	} else {
		buf[0] = 0;
	}
}

static int
jitDisabledByEnvironment(void)
{
	const char *value = getenv("PHARO_PCRE2_NO_JIT");

	return value != NULL && value[0] != 0 && strcmp(value, "0") != 0;
}

PC_API int
pc_init(uint64_t seed)
{
	uint32_t built = 0;
	char *space;

	if (initialised) {
		return 0;
	}
	loadSeed = seed;
	configString(PCRE2_CONFIG_VERSION, pcre2Version, sizeof pcre2Version);
	if ((space = strchr(pcre2Version, ' ')) != NULL) {
		*space = 0;	/* "10.49 2026-09-28" -> "10.49" */
	}
	configString(PCRE2_CONFIG_UNICODE_VERSION, unicodeVersion, sizeof unicodeVersion);
	if (pcre2_config_8(PCRE2_CONFIG_LINKSIZE, &linkSize) < 0) {
		linkSize = 0;
	}
	if (pcre2_config_8(PCRE2_CONFIG_JIT, &built) < 0) {
		built = 0;
	}
	jitTarget[0] = 0;
	if (!built) {
		jitState = PC_JIT_NOT_BUILT;
	} else {
		configString(PCRE2_CONFIG_JITTARGET, jitTarget, sizeof jitTarget);
		if (jitDisabledByEnvironment()) {
			jitState = PC_JIT_DISABLED;
		} else {
			jitState = pcre2_jit_compile_8(NULL, PCRE2_JIT_TEST_ALLOC) == 0 ? PC_JIT_WORKS : PC_JIT_NO_MEMORY;
			pcre2_jit_free_unused_memory_8(NULL);
			PC_JIT_EXEC_MODE();
		}
	}
	initialised = 1;
	return 0;
}

PC_API void
pc_shutdown(void)
{
	if (!initialised) {
		return;
	}
	if (jitState == PC_JIT_WORKS) {
		/* both widths: sljit is static inside each library, with its own
		   executable allocator */
		pcre2_jit_free_unused_memory_8(NULL);
		pcre2_jit_free_unused_memory_32(NULL);
		PC_JIT_EXEC_MODE();
	}
	initialised = 0;
}

PC_API void
pc_info(pc_info_t *out)
{
	if (!initialised) {
		pc_init(0);
	}
	memset(out, 0, sizeof *out);
	out->protocol = PC_PROTOCOL;
	out->pluginVersion = PC_PLUGIN_VERSION;
	out->pcre2Version = pcre2Version[0] ? pcre2Version : PHARO_PCRE2_VERSION;
	out->platform = PC_PLATFORM;
	out->jitState = jitState;
	out->jitTarget = jitTarget;
	out->unicodeVersion = unicodeVersion;
	out->linkSize = linkSize;
	out->matchLimit = PC_MATCH_LIMIT;
	out->depthLimit = PC_DEPTH_LIMIT;
	out->heapLimitKiB = PC_HEAP_LIMIT_KIB;
	out->timeSliceMs = PC_TIME_SLICE_MS;
	out->jitStackMaxKiB = jitState == PC_JIT_NOT_BUILT ? 0 : PC_JIT_STACK_MAX_KIB;
	out->maxPatternLength = PC_MAX_PATTERN_UNITS;
	out->compiledBudget = compiledBudget;
	out->transientBudget = transientBudget;
	out->maxHandles = PC_MAX_HANDLES;
	out->parensCap = PC_PARENS_CAP;
	out->stackGuardKiB = PC_STACK_GUARD_KIB;
	(void)loadSeed;	/* the handle nonce of the next work package */
}
