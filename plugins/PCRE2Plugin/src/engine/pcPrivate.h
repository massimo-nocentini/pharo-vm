/* pcPrivate.h -- declarations shared by the engine files of the PCRE2Plugin
 * (src/engine/pc*.c).  No PCRE2 type: pcre2.h is included only by the engine
 * files that call PCRE2, each with its own PCRE2_CODE_UNIT_WIDTH.
 */

#ifndef PC_PRIVATE_H
#define PC_PRIVATE_H

#include "pcEngine.h"

/* Defaults and caps per platform (SPEC 3.7, DEFAULT-10/-11/-35) */
#define PC_MATCH_LIMIT        UINT64_C(10000000)
#define PC_DEPTH_LIMIT        UINT64_C(10000000)
#define PC_MAX_HANDLES        (UINT64_C(1) << 20)
#ifdef __EMSCRIPTEN__
# define PC_PLATFORM          "emscripten"
# define PC_HEAP_LIMIT_KIB    UINT64_C(16384)
# define PC_TIME_SLICE_MS     UINT64_C(20)
# define PC_JIT_STACK_MAX_KIB UINT64_C(0)
# define PC_MAX_PATTERN_UNITS (UINT64_C(256) << 10)
# define PC_COMPILED_BUDGET   (UINT64_C(32) << 20)
# define PC_COMPILED_CAP      (UINT64_C(256) << 20)
# define PC_TRANSIENT_BUDGET  (UINT64_C(64) << 20)
# define PC_TRANSIENT_CAP     (UINT64_C(256) << 20)
# define PC_PARENS_CAP        UINT64_C(250)
# define PC_STACK_GUARD_KIB   UINT64_C(256)
#else
# define PC_PLATFORM          "native"
# define PC_HEAP_LIMIT_KIB    UINT64_C(262144)
# define PC_TIME_SLICE_MS     UINT64_C(50)
# define PC_JIT_STACK_MAX_KIB UINT64_C(8192)
# define PC_MAX_PATTERN_UNITS (UINT64_C(1) << 20)
# define PC_COMPILED_BUDGET   (UINT64_C(512) << 20)
# define PC_COMPILED_CAP      (UINT64_C(4) << 30)
# define PC_TRANSIENT_BUDGET  (UINT64_C(1) << 30)
# define PC_TRANSIENT_CAP     (UINT64_C(4) << 30)
# define PC_PARENS_CAP        UINT64_C(1000)
# define PC_STACK_GUARD_KIB   UINT64_C(512)
#endif

/* macOS arm64: sljit toggles the thread's JIT write protection (MAP_JIT);
   after every JIT operation of the engine (the allocator probe, a JIT
   compile, a code free, pcre2_jit_free_unused_memory_*) the thread goes back
   to executable mode, the Cogit's resting state.  sljit already ends those
   paths so: this is a cheap belt-and-braces (SPEC 2.5). */
#if defined(__APPLE__) && defined(__aarch64__)
# include <pthread.h>
# define PC_JIT_EXEC_MODE() pthread_jit_write_protect_np(1)
#else
# define PC_JIT_EXEC_MODE() ((void)0)
#endif

#endif /* PC_PRIVATE_H */
