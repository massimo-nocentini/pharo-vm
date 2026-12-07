/* cbkCoroFibers.c -- the stacks of the callback kit's operations on
 * Windows x64 and arm64 (cbkCoroSwitch.h; TimSort's tsCoroFibers.c with a
 * size per stack): Windows Fibers.  Compiles to nothing elsewhere.
 *
 * Why Fibers and not a hand-written switch as on Linux and macOS:
 * SwitchToFiber runs in user mode (no system call) and switches, besides
 * the registers of the ABI (on x64 also rdi, rsi and xmm6-xmm15), the
 * stack base, limit and deallocation stack of the thread's TEB and its
 * fiber-local storage, which structured exception handling, the stack
 * probes of __chkstk and the growth of the stack through its guard page
 * read; it also follows the shadow stack of hardware-enforced stack
 * protection (CET).
 *
 * A stack is a fiber (CreateFiberEx: the stack's size reserved, committed as touched,
 * with the guard page Windows puts below a growing stack; the floating
 * point state switched too).  A switch needs the calling thread to be a
 * fiber: cbk_stack_setup makes it one with ConvertThreadToFiberEx unless it
 * is one already (IsThreadAFiber: a thread that the VM, or a library, made
 * a fiber is never converted twice), and never converts it back (a thread
 * that is a fiber runs exactly as before).  Every resume takes the caller's
 * fiber afresh (GetCurrentFiber). */

#if defined(_WIN32) && !defined(_WIN32_WINNT)
# define _WIN32_WINNT 0x0600	/* IsThreadAFiber (CMakeLists.txt defines the same) */
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "cbkCoroSwitch.h"

#if CBK_CORO_SUPPORTED && defined(_WIN32)

#include <windows.h>

int
cbk_stack_setup(int prepare)
{
	static int failed;	/* ConvertThreadToFiberEx failed once */

	if (IsThreadAFiber()) {
		return 1;
	}
	if (!prepare || failed) {
		return !failed;
	}
	if (!ConvertThreadToFiberEx(NULL, FIBER_FLAG_FLOAT_SWITCH)) {
		failed = 1;
		return 0;
	}
	return 1;
}

const char *
cbk_stack_impl(void)
{
	return "fibers";
}

/* The loop of a stack: the fiber's start routine, never left */
static VOID CALLBACK
stackEntry(LPVOID arg)
{
	cbk_stack *s = arg;

	for (;;) {
		s->main(s);
		cbk_stack_yield(s);
	}
}

size_t
cbk_stack_rounded(size_t size)
{
	return size;	/* (CreateFiberEx keeps the size; s->size is it) */
}

cbk_stack *
cbk_stack_new(size_t size, void (*main)(cbk_stack *))
{
	cbk_stack *s = calloc(1, sizeof *s);

	if (!s) {
		return NULL;
	}
	s->main = main;
	s->size = size;
	s->fiber = CreateFiberEx(0, size, FIBER_FLAG_FLOAT_SWITCH, stackEntry, s);
	if (!s->fiber) {
		free(s);
		return NULL;
	}
	return s;
}

void
cbk_stack_delete(cbk_stack *s)
{
	if (!s) {
		return;
	}
	DeleteFiber(s->fiber);	/* parked, or never started: nothing of it runs */
	free(s);
}

void
cbk_stack_resume(cbk_stack *s)
{
	s->started = 1;
	s->caller = GetCurrentFiber();
	SwitchToFiber(s->fiber);
}

void
cbk_stack_yield(cbk_stack *s)
{
	SwitchToFiber(s->caller);
}

size_t
cbk_stack_used(const cbk_stack *s)
{
	(void)s;
	return 0;	/* not seen through a fiber */
}

/* A fiber's stack bounds are the system's: the stack whose fiber runs now
   is the one that contains the caller */
int
cbk_stack_contains(const cbk_stack *s, const void *address)
{
	(void)address;
	return IsThreadAFiber() && GetCurrentFiber() == s->fiber;
}

#else

typedef int cbk_coro_fibers_unused;	/* (ISO C wants a declaration in every file) */

#endif
