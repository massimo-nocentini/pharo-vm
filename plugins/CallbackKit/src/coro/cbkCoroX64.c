/* cbkCoroX64.c -- the switch of stacks of the callback kit on x86-64
 * System V (TimSort's tsCoroX64.c under the kit's names; Linux: ELF;
 * macOS: Mach-O, whose symbols take a leading underscore and whose hidden
 * symbols are .private_extern): cbk_coro_swap and cbk_coro_frame of
 * cbkCoroSwitch.h.  Compiles to nothing on any other
 * target (Windows x64 uses Fibers, cbkCoroFibers.c).
 *
 * The callee-saved state of the ABI is rbx, rbp, r12-r15, the control bits
 * of MXCSR and the x87 control word; cbk_coro_swap pushes the six registers
 * and the two control words (in one 8-byte slot) on the current stack,
 * stores rsp, loads the other side's and pops the same frame there:
 *
 *   rsp+0   MXCSR (4 bytes), x87 control word (2 bytes)
 *   rsp+8   r15, r14, r13, r12, rbx, rbp
 *   rsp+56  the return address
 *
 * A new stack starts with that frame laid out by cbk_coro_frame: r12 = arg,
 * r13 = entry, rbp = 0, the control words of the creator, and a return
 * into cbk_coro_start, which calls entry(arg) with rsp 16-byte aligned (the
 * ABI's alignment at a call) and traps if it returns.
 *
 * Indirect branch tracking (CET IBT, -fcf-protection): cbk_coro_swap is
 * only called directly and cbk_coro_start only entered by a ret, neither
 * needs an endbr64, but cbk_coro_swap gets one when the code is built for
 * IBT.  A shadow stack (CET SHSTK) cannot follow a ret into another stack:
 * cbkCoroPosix.c refuses to switch when the process runs with one. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cbkCoroSwitch.h"

#if CBK_CORO_SUPPORTED && defined(__x86_64__) && !defined(_WIN32)

#if defined(__APPLE__)
# define CBK_SYMBOL(name) "_" #name
# define CBK_FUNCTION(name) \
	".globl " CBK_SYMBOL(name) "\n" \
	".private_extern " CBK_SYMBOL(name) "\n" \
	".p2align 4\n" \
	CBK_SYMBOL(name) ":\n"
# define CBK_END(name) ""
#else
# define CBK_SYMBOL(name) #name
# define CBK_FUNCTION(name) \
	".globl " #name "\n" \
	".hidden " #name "\n" \
	".type " #name ",@function\n" \
	".p2align 4\n" \
	#name ":\n"
# define CBK_END(name) ".size " #name ",.-" #name "\n"
#endif

#if defined(__CET__) && (__CET__ & 1)
# define CBK_ENDBR "	endbr64\n"
#else
# define CBK_ENDBR ""
#endif

__asm__(
	".text\n"
	/* void cbk_coro_swap(void **save (rdi), void *load (rsi)) */
	CBK_FUNCTION(cbk_coro_swap)
	CBK_ENDBR
	"	pushq %rbp\n"
	"	pushq %rbx\n"
	"	pushq %r12\n"
	"	pushq %r13\n"
	"	pushq %r14\n"
	"	pushq %r15\n"
	"	subq $8, %rsp\n"
	"	stmxcsr (%rsp)\n"
	"	fnstcw 4(%rsp)\n"
	"	movq %rsp, (%rdi)\n"
	"	movq %rsi, %rsp\n"
	"	ldmxcsr (%rsp)\n"
	"	fldcw 4(%rsp)\n"
	"	addq $8, %rsp\n"
	"	popq %r15\n"
	"	popq %r14\n"
	"	popq %r13\n"
	"	popq %r12\n"
	"	popq %rbx\n"
	"	popq %rbp\n"
	"	ret\n"
	CBK_END(cbk_coro_swap)
	/* the first return of a new stack: entry (r13) of arg (r12); the CFI
	 * marks the outermost frame of the stack for unwinders */
	CBK_FUNCTION(cbk_coro_start)
	"	.cfi_startproc\n"
	"	.cfi_undefined %rip\n"
	"	movq %r12, %rdi\n"
	"	callq *%r13\n"
	"	ud2\n"
	"	.cfi_endproc\n"
	CBK_END(cbk_coro_start));

CBK_INTERNAL void cbk_coro_start(void);

/* The slots of the frame, in words from the stack pointer */
enum { CONTROL = 0, R15, R14, R13, R12, RBX, RBP, RETURN, FRAME_WORDS };

void *
cbk_coro_frame(void *top, void (*entry)(void *), void *arg)
{
	uintptr_t aligned = (uintptr_t)top & ~(uintptr_t)15;
	void **frame = (void **)(aligned - FRAME_WORDS * sizeof(void *));
	uint32_t mxcsr;
	uint16_t fcw;

	memset(frame, 0, FRAME_WORDS * sizeof(void *));
	__asm__ volatile ("stmxcsr %0" : "=m" (mxcsr));
	__asm__ volatile ("fnstcw %0" : "=m" (fcw));
	memcpy((char *)&frame[CONTROL], &mxcsr, 4);
	memcpy((char *)&frame[CONTROL] + 4, &fcw, 2);
	frame[R12] = arg;
	frame[R13] = (void *)entry;
	frame[RETURN] = (void *)cbk_coro_start;
	return frame;
}

const char *
cbk_coro_switch_name(void)
{
	return "asm-x86_64-sysv";
}

#else

typedef int cbk_coro_x64_unused;	/* (ISO C wants a declaration in every file) */

#endif
