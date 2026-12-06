/* pcPrivate.h -- declarations shared by the engine files of the PCRE2Plugin
 * (src/engine/pc*.c).  No PCRE2 type: pcre2.h is included only by the engine
 * files that call PCRE2 (pcEngine.c with PCRE2_CODE_UNIT_WIDTH 0, pcWidth8.c
 * and pcWidth32.c with their own width), always with PCRE2_STATIC.  Every
 * function and variable shared between the files is PC_API (hidden): the
 * plugin exports only the VM's entry points.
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
/* 144 KiB, not the 256 of SPEC 3.7: the compiler's recursion also uses the
   JavaScript engine's own stack (wasm frames), which node's V8 (984 KB)
   overflows at about 1750 nesting levels (RangeError: the VM dies), while
   the shadow stack is then at only ~225 KB (~30 KB + 112 B per level).
   144 KiB of shadow stack is ~1050 levels, 60 % of V8's limit (error 133
   first); six kinds of groups nested to the cap (250) take up to 67 KB,
   under half the guard (enginetest --measure-stack, lane engine-wasm). */
# define PC_STACK_GUARD_KIB   UINT64_C(144)
# define PC_FRAMES_KEEP       ((size_t)256 << 10)   /* heap frames kept in the match data after a call */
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
/* 300, not the 1000 of SPEC 3.7: PCRE2's compiler takes about 530 (clang -O3) to 610 (gcc -O3)
   bytes of C stack per nesting level natively, the JIT compiler about 120 more for lookarounds,
   plus about 36 KiB; at 300 levels a compile + JIT compile takes about 220 KB (clang, gcc),
   under half the 512 KiB guard (enginetest --measure-stack checks it; WP2 of the spec).  On
   Emscripten the shadow stack takes about 112 bytes per level: 58 KB at 250 (see the guard). */
# define PC_PARENS_CAP        UINT64_C(300)
# define PC_STACK_GUARD_KIB   UINT64_C(512)
# define PC_FRAMES_KEEP       ((size_t)1 << 20)
#endif
#define PC_PARENS_DEFAULT     UINT32_C(250)          /* PCRE2's own default, for a 0 in the context words */
#define PC_JIT_STACK_START    ((size_t)32 << 10)     /* PCRE2's machine stack before the first retry */
#define PC_JIT_SWEEP_BYTES    ((size_t)1 << 20)      /* pcre2_jit_free_unused_memory after this many freed */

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


/*** pcTrack.c: the only allocator PCRE2 sees (SPEC 3.7) ***/

typedef struct {
	size_t live;            /* bytes allocated and not freed, headers included */
	size_t peak;            /* the highest live since pc_track_begin */
	size_t cap;             /* an allocation that would pass it answers NULL */
	int refused;            /* an allocation answered NULL since pc_track_begin */
	size_t refuseIn;        /* test builds: the refuseIn-th allocation from now fails (0: off) */
} pc_tracker_t;

PC_API extern pc_tracker_t pc_tracker;
/* the two functions of every general context (PCRE2's signatures) */
PC_API void *pc_track_malloc(size_t size, void *data);
PC_API void  pc_track_free(void *block, void *data);
/* before a call: cap = live + room (saturated), peak = live, refused = 0 */
PC_API void  pc_track_begin(uint64_t room);
/* after a call: no cap */
PC_API void  pc_track_end(void);


/*** pcClock.c ***/

PC_API uint64_t pc_now_us(void);	/* a monotonic clock, microseconds */


/*** pcTable.c: the handle table (SPEC 3.3) ***/

/* slot flags */
enum {
	PC_S_NOWINDOW = 1,      /* never windowed: anchored, FIRSTLINE, \G, (*COMMIT), (*SKIP), (*NOTEMPTY_ATSTART) */
	PC_S_BIGSTACK = 2,      /* matches with the width's JIT stack (it hit PCRE2's 32 KiB one) */
	PC_S_JIT = 4,           /* has JIT code */
	PC_S_UTF = 8,           /* compiled with PCRE2_UTF (modes 1 and 3) */
	PC_S_GUARD = 16         /* mode 1, newline ANY or ANYCRLF, and a '^' in the pattern, MATCH_LINE or
	                           STARTLINE (the codes that can call _pcre2_was_newline_8): a subject that
	                           starts with a continuation byte or ends in a cut character is matched in
	                           a guarded copy (pcEngine.c, needsGuard) */
};

typedef struct {
	void *code;             /* a pcre2_code_8 or pcre2_code_32 */
	uint8_t width;          /* 8 or 32 */
	uint8_t mode;           /* PC_MODE_* */
	uint8_t live;
	uint32_t generation;    /* 1 .. 2^20 - 1 */
	uint32_t flags;         /* PC_S_* */
	uint32_t pairs;         /* capture count + 1 */
	uint32_t maxLookbehind;
	uint32_t newline;       /* PCRE2_INFO_NEWLINE */
	size_t chargedBytes;    /* C bytes of the code (tracker) */
	size_t jitBytes;        /* PCRE2_INFO_JITSIZE */
	uint32_t nextFree;      /* the FIFO free list */
} pc_slot;

#define PC_HANDLE_TAG   (UINT64_C(1) << 56)
#define PC_FIELD_BITS   20
#define PC_FIELD_MASK   ((UINT32_C(1) << PC_FIELD_BITS) - 1)

/* draws a nonce from the seed: never 0, never the current nor the previous one */
PC_API void      pc_table_new_nonce(uint64_t seed);
/* adds a live slot (a copy of *proto) and answers its handle in *handle:
   0, PC_TABLE_FULL, or -1 (no memory for the table) */
PC_API int       pc_table_add(const pc_slot *proto, int64_t *handle);
/* the live slot of handle, or NULL */
PC_API pc_slot  *pc_table_get(int64_t handle);
/* removes the slot of a live handle (its copy in *removed): 1, or 0 */
PC_API int       pc_table_remove(int64_t handle, pc_slot *removed);
/* removes the next live slot at or after *cursor (its copy in *removed): 1, or 0 at the end */
PC_API int       pc_table_remove_next(uint32_t *cursor, pc_slot *removed);
PC_API uint32_t  pc_table_live(void);
/* frees the table itself (every code must have been freed) */
PC_API void      pc_table_release(void);


/*** pcEngine.c: shared state ***/

/* statistics slots (SPEC 3.9.2), 0-based */
enum {
	PC_ST_HANDLES, PC_ST_COMPILED_BYTES, PC_ST_JIT_BYTES, PC_ST_TRANSIENT_LIVE, PC_ST_TRANSIENT_PEAK,
	PC_ST_COMPILES, PC_ST_COMPILE_ERRORS, PC_ST_JIT_CODES, PC_ST_JIT_FAILURES, PC_ST_CALLS,
	PC_ST_MATCHES, PC_ST_JIT_STACK_RETRIES, PC_ST_FALLBACKS, PC_ST_WIDENED, PC_ST_INCOMPLETE,
	PC_ST_BUDGET_REFUSALS, PC_ST_FREED, PC_ST_STALE, PC_ST_WINDOW_RETRIES, PC_ST_BUGS
};
PC_API extern uint64_t pc_stat[PC_STAT_SLOTS];

/* the compile recursion guard (SPEC 3.7): non-zero when the stack is deeper
   than the guard below the address pc_compile recorded */
PC_API int pc_stack_guard(uint32_t depth, void *data);


/*** pcWidth8.c, pcWidth32.c (pcWidth.inc): the width-generic engine ***/

typedef struct {
	uint32_t options;       /* the complete compile options (the image's and the plugin's) */
	uint32_t newline;       /* PCRE2_NEWLINE_*, never 0 */
	uint32_t bsr;           /* PCRE2_BSR_*, never 0 */
	size_t maxLength;       /* pcre2_set_max_pattern_length */
	uint32_t parens;        /* pcre2_set_parens_nest_limit, clamped */
	uint32_t extra;         /* pcre2_set_compile_extra_options */
	size_t maxCompiled;     /* pcre2_set_max_pattern_compiled_length: the remaining compiled budget */
	int jit;                /* 1: pcre2_jit_compile */
} pc_cargs;

typedef struct {
	void *code;             /* NULL when PCRE2 refused the pattern */
	int error;              /* that compile error (>= 100) */
	size_t errorOffset;
	int jitCalled;
	int jitRc;              /* pcre2_jit_compile's answer */
	size_t jitSize;         /* PCRE2_INFO_JITSIZE */
	size_t size;            /* PCRE2_INFO_SIZE */
	uint32_t captures, nameCount, nameEntrySize, allOptions, extraOptions;
	uint32_t backrefMax, minLength, matchEmpty, maxLookbehind, newline, hasCrOrLf;
	uint32_t firstCodeType; /* PCRE2_INFO_FIRSTCODETYPE: 2 = STARTLINE (the startline scan) */
} pc_cresult;

/* the limits of one scan or substitute call, resolved (SPEC 3.9.4) */
typedef struct {
	uint32_t matchLimit;    /* L */
	uint32_t depthLimit;
	uint32_t heapLimitKiB;
	uint32_t jitStackMaxKiB;
	uint64_t sliceUs;       /* the time slice; 0: none (no windows, no deadline) */
	uint64_t deadline;      /* pc_now_us() after which the call ends between matches or windows; 0: none */
	int noWindows;          /* the limits' flag PC_L_NOWINDOWS */
} pc_limits;

/* W of a call: in [1, Wmax], Wmax = clamp(L / 1000, 1, 65536) (SPEC 3.6.1) */
#define PC_WINDOW_CAP UINT32_C(65536)

typedef struct {
	const void *subject;    /* in the code's width (widened when needed) */
	size_t length;
	size_t start;
	uint32_t options;       /* the image's match options, kept for every match */
	int validated;          /* PCRE2_NO_UTF_CHECK from the first match (the validated flag) */
	int noJit;              /* PCRE2_NO_JIT for every match */
	uint32_t window;        /* W of the operation so far (header [6]); 0 at its start */
	uint32_t max;           /* matches to record */
	uint32_t *records;      /* max x pairs x 2 units */
	pc_callout_fn callout;  /* pc_scan_callouts: the callout function (the scan has contexts of its own), else NULL */
	void *calloutCtx;
} pc_scan_args;

typedef struct {
	uint32_t count;         /* matches recorded */
	size_t next;            /* where the next call starts */
	uint32_t nextOptions;   /* 0 or PCRE2_NOTEMPTY_ATSTART */
	uint32_t flags;         /* PC_H_* */
	size_t errorOffset;     /* UTF errors: pcre2_get_startchar */
	uint32_t window;        /* W at return (header [6]) */
	uint32_t retries;       /* windows retried with W / 2 after a MATCHLIMIT (header [9]) */
} pc_scan_out;

/* a substitution call (SPEC 3.9.5): the subject and replacement in the
   code's width (widened when needed), the destination in that width */
typedef struct {
	const void *subject;
	size_t length;
	const void *replacement;
	size_t replacementLength;
	void *dest;
	size_t destUnits;
	uint32_t options;       /* the image's match options but NOTEMPTY_ATSTART, kept for every match */
	uint32_t sflags;        /* SUBSTITUTE_EXTENDED, _UNSET_EMPTY, _UNKNOWN_UNSET, _LITERAL */
	int global;             /* SUBSTITUTE_GLOBAL: every match, else the first only */
	int validated;
	int noJit;
} pc_subst_args;

/* the operation's state (the state words, SPEC 3.9.5), updated in place */
typedef struct {
	size_t next;            /* [0] where the next pcre2_match starts */
	uint32_t nextOptions;   /* [1] 0 or PCRE2_NOTEMPTY_ATSTART */
	size_t copiedUpTo;      /* [2] the subject is copied (or replaced) up to here */
	size_t written;         /* [3] units written to dest */
	size_t count;           /* [4] substitutions so far */
	size_t needed;          /* [5] out, OVERFLOW: units the pending step writes from [3] */
	size_t replError;       /* [6] out: the offset in the replacement of a replacement error */
	uint32_t window;        /* [7] W */
	uint32_t flags;         /* [8] out: PC_H_* */
	uint32_t phase;         /* [9] 0 matching, 1 the tail only */
	uint32_t retries;       /* window retries of this call */
} pc_subst_state;

#ifdef PC_TESTING
/* pc_test_force_window: every windowable call uses windows of this size
   (no adaptation, even without a time slice); 0: off */
PC_API extern uint32_t pc_forced_window;
# define PC_FORCED_WINDOW pc_forced_window
#else
# define PC_FORCED_WINDOW UINT32_C(0)
#endif

PC_API int   pc_w8_init(void);	/* 0, or -1 when a context could not be created */
PC_API void  pc_w8_shutdown(void);
PC_API void  pc_w8_compile(const void *units, size_t length, const pc_cargs *args, pc_cresult *out);
PC_API void  pc_w8_free(void *code);
PC_API int   pc_w8_name_table(void *code, uint8_t *dst, size_t cap, size_t *written);
PC_API void  pc_w8_free_unused_jit(void);
PC_API void  pc_w8_release_caches(void);	/* the match data and the JIT stack */
PC_API int   pc_w8_scan(pc_slot *slot, const pc_scan_args *args, const pc_limits *limits, pc_scan_out *out);
PC_API int   pc_w8_substitute(pc_slot *slot, const pc_subst_args *args, const pc_limits *limits, pc_subst_state *st);

PC_API int   pc_w8_callout_enumerate(void *code, uint32_t *out, size_t cap, size_t *count);
PC_API int   pc_w32_init(void);
PC_API void  pc_w32_shutdown(void);
PC_API void  pc_w32_compile(const void *units, size_t length, const pc_cargs *args, pc_cresult *out);
PC_API void  pc_w32_free(void *code);
PC_API int   pc_w32_name_table(void *code, uint8_t *dst, size_t cap, size_t *written);
PC_API void  pc_w32_free_unused_jit(void);
PC_API void  pc_w32_release_caches(void);	/* the match data and the JIT stack */
PC_API int   pc_w32_scan(pc_slot *slot, const pc_scan_args *args, const pc_limits *limits, pc_scan_out *out);
PC_API int   pc_w32_substitute(pc_slot *slot, const pc_subst_args *args, const pc_limits *limits, pc_subst_state *st);
PC_API int   pc_w32_callout_enumerate(void *code, uint32_t *out, size_t cap, size_t *count);

#endif /* PC_PRIVATE_H */
