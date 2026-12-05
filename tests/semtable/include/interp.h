/* Stand-in for the interp.h that Slang generates for the 64-bit Spur VM
   (generated/64/vm/include/interp.h): what sqExternalSemaphores.c and the
   headers it includes read.  The test is 64-bit only (sqInt is 8 bytes). */
#ifndef INTERP_H__
#define INTERP_H__
#define VM_PROXY_MAJOR 1
#define VM_PROXY_MINOR 15
#define SQ_VI_BYTES_PER_WORD 8
#define BaseHeaderSize 8
#define BytesPerOop 8
#define BytesPerWord 8
#define STACKVM 1
#define COGVM 1
#endif
