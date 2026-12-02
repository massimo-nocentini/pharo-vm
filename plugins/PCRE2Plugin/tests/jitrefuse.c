/* jitrefuse.c -- for the lane engine-jitrefused of run-c-tests.sh: linked
 * with -Wl,--wrap=mmap, it refuses every mapping that asks for PROT_EXEC,
 * as a system that forbids executable memory would.  sljit's allocator
 * (deps/sljit/sljit_src/allocator_src/sljitExecAllocatorPosix.c) then
 * fails, so PCRE2_JIT_TEST_ALLOC fails (JIT state 1) and every JIT compile
 * answers PCRE2_ERROR_NOMEMORY (compile's info[6] = 3); the answers must
 * stay those of the other lanes.  The JIT stacks (PROT_READ | PROT_WRITE)
 * are mapped as usual.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/types.h>

void *__real_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
void *__wrap_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);

void *
__wrap_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
	if (prot & PROT_EXEC) {
		errno = EACCES;
		return MAP_FAILED;
	}
	return __real_mmap(addr, length, prot, flags, fd, offset);
}
