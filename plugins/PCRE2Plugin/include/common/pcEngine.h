/* pcEngine.h -- the interface between the glue of the PCRE2Plugin
 * (src/common/PCRE2Plugin.c, the only file that includes VM headers) and its
 * engine (src/engine/pc*.c, which wrap PCRE2 10.49: the 8-bit library for
 * ByteStrings and ByteArrays, the 32-bit library for WideStrings).  It holds
 * no VM type and no PCRE2 type.
 *
 * The engine never builds an object: the glue validates the arguments,
 * copies every input word array into C locals (rule R9), calls the engine,
 * then allocates and fills the answer.  The engine checks again what it
 * depends on (options, ranges, kinds) and answers misuse as the PC_E_* codes
 * below, which the glue maps to primitive failures.  Single-threaded by
 * contract: the VM calls primitives from one thread (test builds count
 * nested engine calls, pc_test_reentrancy_check).
 *
 * Offsets are 0-based code units: one unit is one character of a ByteString
 * (mode 0) or a WideString (modes 2 and 3), one byte of UTF-8 (mode 1).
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

/* The compile modes (SPEC 3.4): the library, and the options the plugin adds */
enum {
	PC_MODE_LATIN1 = 0,     /* 8-bit, NEVER_UTF: ByteStrings, raw bytes */
	PC_MODE_UTF8 = 1,       /* 8-bit, UTF: UTF-8 bytes */
	PC_MODE_WIDE = 2,       /* 32-bit, NEVER_UTF: WideStrings, any 32-bit value is a character */
	PC_MODE_UTF32 = 3       /* 32-bit, UTF: valid code points only */
};

/* Statuses (answers, never failures) */
enum {
	PC_END = 0,             /* scan, substitute: no further match */
	PC_FULL = 1,            /* scan: the buffer is full; substitute: OVERFLOW */
	PC_INCOMPLETE = 2,      /* scan, substitute: the time slice is over */
	PC_OVER_BUDGET = 1,     /* compile: the compiled or transient budget refused it */
	PC_TABLE_FULL = 2,      /* compile: 2^20 live handles */
	PC_NOT_REPRESENTABLE = 3, /* compile: a character the mode cannot hold */
	PC_E_INTERNAL = 99      /* the engine's own consistency check failed (a plugin bug) */
};

/* Misuse, mapped by the glue to primitive failures */
enum {
	PC_E_NOTFOUND = -1001,  /* stale, freed or forged handle -> PrimErrNotFound */
	PC_E_KIND = -1002,      /* wrong kind of object (bytes vs words) -> PrimErrBadArgument */
	PC_E_RANGE = -1003,     /* offset or resume state out of range -> PrimErrBadIndex */
	PC_E_OPTION = -1004,    /* an option bit or a number out of range -> PrimErrBadArgument */
	PC_E_BUFFER = -1005,    /* a destination too small -> PrimErrBadArgument */
	PC_E_ALIAS = -1006      /* an output that is also an input -> PrimErrBadArgument */
};

/* Flags of compile's info[15] */
enum {
	PC_INFO_WINDOWABLE = 1,     /* time-sliced windows are possible (JIT code and a windowable pattern, SPEC 10) */
	PC_INFO_HASCRORLF = 2,      /* PCRE2_INFO_HASCRORLF */
	PC_INFO_CONVERTED = 4,      /* the plugin narrowed, widened or encoded the pattern */
	PC_INFO_PREADVANCE = 8      /* reserved: always 0 (SPEC section 10, no pre-advance mirror) */
};

/* Flags of the scan header's [4] (and of the substitute state's [8]) */
enum {
	PC_H_JIT = 1,               /* at least one pcre2_match of the call ran JIT code */
	PC_H_JITSTACK = 2,          /* a JIT stack retry happened */
	PC_H_FALLBACK = 4,          /* the interpreter took over after the JIT stack retry */
	PC_H_WIDENED = 8,           /* a ByteString subject was widened for a 32-bit code */
	PC_H_WINDOWS = 16,          /* time-sliced windows were used */
	PC_H_BUDGET = 32,           /* the transient budget refused an allocation */
	PC_H_VALIDATED = 64         /* PCRE2's UTF check was skipped by the validated flag */
};

/* Flags of the limits' [5] */
enum {
	PC_L_NOJIT = 1,             /* PCRE2_NO_JIT for every match of the call */
	PC_L_NOWINDOWS = 2,         /* no time-sliced windows */
	PC_L_VALIDATED = 4          /* the subject was validated by an earlier call (UTF modes, read-only) */
};

/* Sizes of the word arrays */
enum {
	PC_CONTEXT_WORDS = 8,
	PC_INFO_WORDS = 16,
	PC_LIMIT_WORDS = 8,
	PC_HEADER_WORDS = 12,
	PC_STATE_WORDS = 12,
	PC_STAT_SLOTS = 20,
	PC_MAX_MATCHES = 65535
};

#define PC_UNSET32 UINT32_C(0xFFFFFFFF)	/* an unset offset (PCRE2_UNSET narrowed) */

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
	uint64_t maxPatternLength;    /* 14 default (and maximum) pattern length, code units */
	uint64_t compiledBudget;      /* 15 current budget of the compiled codes, bytes */
	uint64_t transientBudget;     /* 16 current transient budget of one call, bytes */
	uint64_t maxHandles;          /* 17 handle table capacity */
	uint64_t parensCap;           /* 18 cap of the parentheses nesting limit */
	uint64_t stackGuardKiB;       /* 19 compile stack guard, KiB */
} pc_info_t;

enum { PC_INFO_SLOTS = 19 };

/* A pattern, subject or replacement: the units of a bytes object
   (ByteString, ByteSymbol, ByteArray: wide = 0) or a words object
   (WideString, WideSymbol, WordArray: wide = 1), read in place */
typedef struct {
	const void *units;
	size_t length;          /* in units */
	int wide;               /* 1: 32-bit units, 0: bytes */
	int isByteArray;        /* exact class ByteArray (mode 1: the bytes are UTF-8 as they are) */
	int readOnly;           /* the object is immutable (the validated flag, SPEC 3.9.4) */
} pc_text;

/* Called by initialiseModule with a seed that differs between loads;
   reads PHARO_PCRE2_NO_JIT, probes the JIT allocator, creates the
   per-width contexts and draws the handle nonce.  Idempotent until
   pc_shutdown.  Answers 0. */
PC_API int  pc_init(uint64_t seed);
/* Called by shutdownModule: frees every code, context, match data and JIT
   stack, and the unused JIT memory of both widths. */
PC_API void pc_shutdown(void);
/* Fills *out (initialising the engine first if needed). */
PC_API void pc_info(pc_info_t *out);
/* The statistics of primitiveStatistics (SPEC 3.9.2), PC_STAT_SLOTS values. */
PC_API void pc_stats(uint64_t out[20]);

/* Compiles pattern in mode (PC_MODE_*) with the image's compile options and
   context words (SPEC 3.9.3).  Answers a handle (>= 2^56) or a status
   (PC_OVER_BUDGET, PC_TABLE_FULL, PC_NOT_REPRESENTABLE, PCRE2's compile
   error 101..220) and fills info[0..15]; or a PC_E_* code (misuse: nothing
   written). */
PC_API int64_t pc_compile(const pc_text *pattern, int mode, uint32_t options, const uint32_t ctx[8],
                          uint32_t info[16]);
/* 1 when a live code was freed, 0 when the handle is not live. */
PC_API int     pc_free(int64_t handle);
/* Frees every code and draws a new nonce: every handle becomes stale.
   Answers the number of codes freed. */
PC_API int     pc_free_all(void);
/* The width (8 or 32), mode and pairs (capture count + 1) of a live code;
   PC_E_NOTFOUND otherwise. */
PC_API int     pc_handle_info(int64_t handle, int *width, int *mode, uint32_t *pairs);
/* PCRE2's raw name table into dst (SPEC 3.9.6): 0, PC_E_NOTFOUND or
   PC_E_BUFFER (*written says the size needed). */
PC_API int     pc_name_table(int64_t handle, uint8_t *dst, size_t cap, size_t *written);
/* Find matches of a code in subject from start (SPEC 3.6, 3.9.4): records
   from buf[12], the header buf[0..11] written at return (headerIn is the
   glue's copy of the header's input slots [6] and [8]).  Answers PC_END,
   PC_FULL, PC_INCOMPLETE, a negative PCRE2 code, or a PC_E_* code (misuse:
   nothing written). */
PC_API int     pc_scan(int64_t handle, const pc_text *subject, size_t start, uint32_t options,
                       const uint32_t limits[8], uint32_t max, const uint32_t headerIn[12],
                       uint32_t *buf, size_t bufUnits);
/* Replaces the matches of a code in subject with PCRE2's expansion of
   repl (SPEC 3.9.5): one pcre2_substitute(... MATCHED | REPLACEMENT_ONLY
   | OVERFLOW_LENGTH ...) per match of the scan loop, the gaps and the tail
   copied by the engine.  dest has destUnits units of the code's width
   (bytes for an 8-bit code, 32-bit words for a 32-bit one).  stateIn is
   the glue's copy of the state words (all read before anything is
   written); stateOut[0..11] is written at return:
     [0] next start, [1] next options (0 or NOTEMPTY_ATSTART), [2] the
     subject is copied up to here, [3] units written to dest, [4]
     substitutions so far, [5] OVERFLOW: units the pending step writes from
     [3] (grow dest to at least [3] + [5]), [6] the offset in the
     replacement of a replacement error, [7] W, [8] flags (PC_H_*), [9]
     phase (0 matching, 1 the tail only), [10] the resume flag (reserved,
     0), [11] the elapsed microseconds of the call (the monotonic clock
     of the scan header's [7]; ignored on input).
   The image starts with [0] = the start offset, [2] = where the copy of
   the subject starts (the start offset, or 0 to keep the prefix), every
   other word 0.  A NOTEMPTY_ATSTART in options applies at [0] like the
   state's [1], in the operation's first call only (the one with [7] = 0;
   every call answers [7] >= 1), so the image may pass the same options to
   every call.  Answers PC_END (dest[0, [3]) is the result), PC_FULL
   (OVERFLOW: grow dest, keep what is written, call again with the state),
   PC_INCOMPLETE (call again with the state), a negative PCRE2 code, or a
   PC_E_* code (misuse: nothing written; an invalid state is PC_E_RANGE). */
PC_API int     pc_substitute(int64_t handle, const pc_text *subject, const pc_text *repl, uint32_t options,
                             const uint32_t limits[8], void *dest, size_t destUnits,
                             const uint32_t stateIn[12], uint32_t stateOut[12]);

/* A callout of a scan with callouts (pc_scan_callouts; Phase 2 SPEC 4.5,
   D-callbacks 8.2): PCRE2's callout block, its offsets in the code's units
   (bytes of UTF-8 in mode 1), its texts in the code's width (wide = 1: 32-bit
   units).  ovector has 2 * captureTop offsets, SIZE_MAX for an unset one. */
typedef struct {
	uint32_t number;            /* (?Cn), 255 for an automatic callout, 0 for a string callout */
	const void *string;         /* (?C"text"): its units, NULL for a numbered callout */
	size_t stringLength;
	size_t stringOffset;        /* in the pattern */
	size_t position;            /* current_position */
	size_t startMatch;
	uint32_t captureTop;
	uint32_t captureLast;
	const size_t *ovector;
	const void *mark;           /* the latest (*MARK) name, NULL for none */
	size_t markLength;
	size_t patternPosition;
	size_t nextItemLength;
	uint32_t flags;             /* PCRE2_CALLOUT_STARTMATCH 1, PCRE2_CALLOUT_BACKTRACK 2 */
	int wide;
	const void *subject;        /* the units the scan matches (the caller's copy, widened when needed) */
	size_t subjectLength;
} pc_callout;

/* What a callout answers PCRE2: 0 go on, > 0 fail here (backtrack), < 0 end
   the match with that code (PCRE2_ERROR_CALLOUT -37 for an aborted one);
   -1 (no match), -2 (partial) and the misuse codes PC_E_* end it with -37 */
typedef int (*pc_callout_fn)(void *ctx, const pc_callout *callout);
#define PC_ERROR_CALLOUT (-37)

/* pc_scan with callouts: every callout of the code (numbered, string or
   automatic) calls fn(ctx, ...), which may run anything, another scan or a
   compile of the engine included (each call keeps its own state: this scan
   matches with a match context, match data and JIT stack of its own, and
   the engine's per-call state is saved around fn).  The subject must stay
   where it is until the call returns (the glue gives a C copy: R-K4).  It
   is never windowed (a retried window would run callouts twice, DC-32).
   Answers as pc_scan; a negative answer of fn ends the scan with that
   code. */
PC_API int     pc_scan_callouts(int64_t handle, const pc_text *subject, size_t start, uint32_t options,
                                const uint32_t limits[8], uint32_t max, const uint32_t headerIn[12],
                                uint32_t *buf, size_t bufUnits, pc_callout_fn fn, void *ctx);
/* The callouts of a live code (pcre2_callout_enumerate; no callback into
   the image): count entries of 5 words into out (number, string offset in
   the pattern or PC_UNSET32 for a numbered one, string length, pattern
   position, next item length), up to cap entries; *count says how many
   there are.  0, or PC_E_NOTFOUND. */
PC_API int     pc_callout_enumerate(int64_t handle, uint32_t *out, size_t cap, size_t *count);

/* C memory for the glue (which never calls malloc: rule R1): a scan with
   callouts' copy of its subject and its records; NULL when there is none */
PC_API void   *pc_scratch(size_t bytes);
/* whether bytes of the plugin's own per-call copies fit the transient budget */
PC_API int     pc_scratch_fits(size_t bytes);
PC_API void    pc_scratch_free(void *p);

/* The argument checks of pc_compile, pc_scan and pc_substitute alone, in
   the order of the primitive contract (SPEC 3.2): 0 or the PC_E_* code the
   call would answer, without compiling, matching or writing anything.  The
   glue calls them before it tests whether its destinations are mutable
   (PrimErrNoModification comes after the range checks), then calls the
   engine, which checks everything again.  pc_scan_check sets *needUnits to
   the units the scan buffer needs (header and max records); the buffer
   size itself is not checked (PC_E_BUFFER after it means too small). */
PC_API int     pc_compile_check(const pc_text *pattern, int mode, uint32_t options, const uint32_t ctx[8]);
PC_API int     pc_scan_check(int64_t handle, const pc_text *subject, size_t start, uint32_t options,
                             const uint32_t limits[8], uint32_t max, const uint32_t headerIn[12],
                             size_t *needUnits);
PC_API int     pc_substitute_check(int64_t handle, const pc_text *subject, const pc_text *repl, uint32_t options,
                                   const uint32_t limits[8], size_t destUnits, const uint32_t stateIn[12]);

/* PCRE2's message for a compile or match error code into buf (NUL
   terminated): its length, or a negative value for an unknown code. */
PC_API int     pc_error_message(int code, char *buf, size_t cap);
/* The number of UTF-8 characters in p[0, n): valid sequences (shortest form,
   no surrogate, at most U+10FFFF), and every byte that does not start one
   counts as one character (PCRE2Utf8 class>>decode: makes it U+FFFD). */
PC_API size_t  pc_utf8_count(const uint8_t *p, size_t n);
/* The offset after skipping count characters (as pc_utf8_count counts them)
   from `from` (stops at n). */
PC_API size_t  pc_utf8_skip(const uint8_t *p, size_t n, size_t from, size_t count);
/* Sets the budgets (0 = the default; clamped to the caps). */
PC_API void    pc_set_budgets(uint64_t compiled, uint64_t transient);

#ifdef PC_TESTING	/* only the C test lanes define it */
PC_API void     pc_test_force_jit_state(int state);    /* PC_JIT_*, or -1: the probed state */
PC_API uint32_t pc_test_reentrancy_check(void);        /* engine calls that nested (must stay 0) */
PC_API void     pc_test_set_parens_cap(uint32_t cap);  /* 0 restores PC_PARENS_CAP */
PC_API size_t   pc_test_tracker_live(void);            /* bytes PCRE2 holds through the tracker */
PC_API void     pc_test_refuse_allocations(size_t n);  /* the n-th tracked allocation from now fails (0: off) */
PC_API void     pc_test_release_caches(void);          /* frees the cached match data and JIT stacks */
PC_API void     pc_test_force_window(uint32_t w);      /* windowable calls use windows of w positions, fixed; 0: off */
#endif

#endif /* PC_ENGINE_H */
