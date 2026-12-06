/* cbkCoroSwitch.h -- the stacks the kit's operations run on, one
 * implementation per target, each in its own file of src/coro that
 * compiles to nothing elsewhere (TimSort's src/coro generalised: a stack
 * size per stack, the kit's names; DC-37 keeps TimSort's own copy):
 *
 *   cbkCoroPosix.c   Linux and macOS: the stacks are mmap'ed with a guard
 *                    page, committed as touched; the switch is hand-written,
 *   cbkCoroX64.c       x86-64 System V (ELF and Mach-O spelling),
 *   cbkCoroA64.c       AArch64 (ELF with BTI landing pads; Mach-O);
 *   cbkCoroFibers.c  Windows x64 and arm64: Fibers.
 *
 * Private to src/core and tests/kittest.c.  No VM header.
 *
 * A stack runs a loop: main(stack) runs one operation (the job), then the
 * stack yields to its caller and is parked until the next resume, which
 * starts the next job given to it (the core keeps CBK_STACK_CACHE parked
 * stacks).  Every resume saves the caller's context afresh, so a stack may
 * be resumed from any depth of the caller's C stack: an operation started
 * by one primitive call is resumed by later ones, from wherever the
 * interpreter calls them. */
#ifndef CBK_CORO_SWITCH_H
#define CBK_CORO_SWITCH_H
#include <stddef.h>
#include <stdint.h>
#include "cbk.h"

#if CBK_CORO_SUPPORTED

/* AddressSanitizer must be told of every switch of stacks
 * (__sanitizer_start_switch_fiber, __sanitizer_finish_switch_fiber), else
 * it takes the other stack for an overflow of this one */
#if defined(__SANITIZE_ADDRESS__)
# define CBK_CORO_ASAN 1
#elif defined(__has_feature)
# if __has_feature(address_sanitizer)
#  define CBK_CORO_ASAN 1
# endif
#endif
#ifndef CBK_CORO_ASAN
# define CBK_CORO_ASAN 0
#endif

typedef struct cbk_stack cbk_stack;

struct cbk_stack {
	void (*main)(cbk_stack *);	/* runs the job (cbkCore.c) */
	void *job;			/* the operation to run at the next start */
	size_t size;			/* usable bytes */
	int started;			/* resumed at least once: main's loop runs */
	int quit;			/* cbk_stack_delete: leave the loop for good */
#if defined(_WIN32)
	void *fiber;			/* CreateFiberEx */
	void *caller;			/* the fiber that resumed it last */
#else
	void *sp;			/* the stack pointer of the parked side, */
	void *callerSp;			/* of the caller, saved by every resume */
	void *map;			/* the mapping: the guard page, then the stack */
	size_t mapSize;
	unsigned char *low;		/* the stack: low .. low + size */
# if CBK_CORO_ASAN
	const void *callerBottom;	/* the caller's stack, as ASan knows it */
	size_t callerSize;
# endif
#endif
};

/* 1 when stacks can be switched here, 0 when not: Linux, when the process
 * runs with a shadow stack (x86-64 CET, AArch64 GCS), which a hand-written
 * switch would break; Windows, when the thread could not be made a fiber.
 * With prepare, Windows makes the calling thread a fiber unless it is one
 * already (IsThreadAFiber: never twice, whoever converted it, TimSort
 * included); without, nothing changes. */
CBK_INTERNAL int cbk_stack_setup(int prepare);

/* The name of the switch */
CBK_INTERNAL const char *cbk_stack_impl(void);

/* A new stack of size usable bytes whose loop calls main; NULL when out of
   memory */
CBK_INTERNAL cbk_stack *cbk_stack_new(size_t size, void (*main)(cbk_stack *));
/* The usable size cbk_stack_new gives for size (rounded up to pages where
   the backend maps the stack) */
CBK_INTERNAL size_t cbk_stack_rounded(size_t size);

/* Frees a stack that is parked between two jobs, or was never resumed */
CBK_INTERNAL void cbk_stack_delete(cbk_stack *s);

/* The caller side: runs the stack until it yields */
CBK_INTERNAL void cbk_stack_resume(cbk_stack *s);

/* The stack side: back to the caller of the last resume, until the next */
CBK_INTERNAL void cbk_stack_yield(cbk_stack *s);

/* The bytes of s ever written (from the lowest non-zero word of the
   mapping, which starts zeroed), 0 where this cannot be seen (fibers) */
CBK_INTERNAL size_t cbk_stack_used(const cbk_stack *s);

/* Whether address lies in s's usable stack (0 for fibers, whose bounds are
   the system's: cbk_stack_contains then compares with the thread's
   current fiber instead) */
CBK_INTERNAL int cbk_stack_contains(const cbk_stack *s, const void *address);

#if !defined(_WIN32)
/* The hand-written switch (cbkCoroX64.c, cbkCoroA64.c).  cbk_coro_swap
 * pushes the callee-saved registers on the current stack, stores the stack
 * pointer in *save, loads load as the stack pointer, pops the registers
 * saved there and returns into that side.  cbk_coro_frame lays out, below
 * top (16-byte aligned), the frame a first cbk_coro_swap pops: it returns
 * into a trampoline that calls entry(arg) with a zero frame pointer (the
 * end of the chain for unwinders); entry never returns.  Answers the stack
 * pointer to load. */
CBK_INTERNAL void cbk_coro_swap(void **save, void *load);
CBK_INTERNAL void *cbk_coro_frame(void *top, void (*entry)(void *), void *arg);
CBK_INTERNAL const char *cbk_coro_switch_name(void);
#endif

#endif /* CBK_CORO_SUPPORTED */
#endif
