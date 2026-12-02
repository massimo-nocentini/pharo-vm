/* pcEngine.h -- the interface between the glue of the PCRE2Plugin
 * (src/common/PCRE2Plugin.c, the only file that includes VM headers) and its
 * engine (src/engine/pc*.c, which wrap PCRE2 10.49: the 8-bit library for
 * ByteStrings and ByteArrays, the 32-bit library for WideStrings).  It holds
 * no VM type and no PCRE2 type.
 *
 * The engine never builds an object: the glue validates the arguments,
 * calls the engine, then allocates and fills the answer.  Single-threaded by
 * contract: the VM calls primitives from one thread.
 *
 * This revision (WP1 of the spec) has the module's life cycle and the
 * information of primitiveInfo; compile, scan, substitute and the handle
 * table follow.
 */

#ifndef PC_ENGINE_H
#define PC_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
# define PC_API __attribute__((visibility("hidden")))   /* never exported from libPCRE2Plugin */
#else
# define PC_API
#endif

#define PC_PROTOCOL 1
#define PC_PLUGIN_VERSION "PCRE2Plugin 1.0"

/* The process-wide JIT state (primitiveInfo slot 5) */
enum {
	PC_JIT_WORKS = 0,       /* pcre2_jit_compile_8(NULL, PCRE2_JIT_TEST_ALLOC) answered 0 */
	PC_JIT_NO_MEMORY = 1,   /* the probe failed: no executable memory */
	PC_JIT_NOT_BUILT = 2,   /* the libraries have no JIT (Emscripten, PCRE2_PLUGIN_JIT OFF) */
	PC_JIT_DISABLED = 3     /* PHARO_PCRE2_NO_JIT was set when the module was loaded */
};

/* What primitiveInfo answers, slot by slot (1-based slot numbers) */
typedef struct {
	uint32_t protocol;            /*  1 PC_PROTOCOL */
	const char *pluginVersion;    /*  2 PC_PLUGIN_VERSION */
	const char *pcre2Version;     /*  3 PCRE2_CONFIG_VERSION up to its space: "10.49" */
	const char *platform;         /*  4 "native" or "emscripten" */
	uint32_t jitState;            /*  5 PC_JIT_* */
	const char *jitTarget;        /*  6 PCRE2_CONFIG_JITTARGET, "" without the JIT */
	const char *unicodeVersion;   /*  7 PCRE2_CONFIG_UNICODE_VERSION */
	uint32_t linkSize;            /*  8 PCRE2_CONFIG_LINKSIZE of the 8-bit library */
	uint64_t matchLimit;          /*  9 default match limit */
	uint64_t depthLimit;          /* 10 default depth limit */
	uint64_t heapLimitKiB;        /* 11 default heap limit, KiB */
	uint64_t timeSliceMs;         /* 12 default time slice, ms */
	uint64_t jitStackMaxKiB;      /* 13 default JIT stack maximum, KiB (0 without the JIT) */
	uint64_t maxPatternLength;    /* 14 default maximum pattern length, code units */
	uint64_t compiledBudget;      /* 15 current budget of the compiled codes, bytes */
	uint64_t transientBudget;     /* 16 current transient budget of one call, bytes */
	uint64_t maxHandles;          /* 17 handle table capacity */
	uint64_t parensCap;           /* 18 cap of the parentheses nesting limit */
	uint64_t stackGuardKiB;       /* 19 compile stack guard, KiB */
} pc_info_t;

enum { PC_INFO_SLOTS = 19 };

/* Called by initialiseModule with a seed that differs between loads;
   reads PHARO_PCRE2_NO_JIT and probes the JIT allocator.  Idempotent until
   pc_shutdown.  Answers 0. */
PC_API int  pc_init(uint64_t seed);
/* Called by shutdownModule: releases everything the engine holds. */
PC_API void pc_shutdown(void);
/* Fills *out (initialising the engine first if needed). */
PC_API void pc_info(pc_info_t *out);

#endif /* PC_ENGINE_H */
