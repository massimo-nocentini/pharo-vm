/* fakevm.h -- a stand-in for the VM, for the kit's glue tests (kittest.c,
 * lanes coro, coro-asan and wasm of run-c-tests.sh): a struct
 * VirtualMachine whose functions work on objects of this file, in the
 * manner of the plugins' fake VMs (SQLitePlugin's tests/fakevm.h), smaller.
 *
 * An object is a malloc'd record and its oop the record's address
 * (8-aligned).  Immediates are tagged as in 64-bit Spur: a SmallInteger
 * (value << 3) | 1, a Character (code << 3) | 2, a SmallFloat64
 * (index << 3) | 4, the index into a table of doubles of this file.
 * Formats: 0 (nil, true, false), 1 (fixed slots: classes, the op), 2
 * (Array), 7 (a forwarder: no class, no body), 10 (32-bit words:
 * WideString, WideSymbol, WordArray, BoxedFloat64), 16 (bytes: ByteString,
 * ByteSymbol, ByteArray, LargePositive/NegativeInteger).
 *
 * The kit-stack rule (R-K2): every function of the proxy checks whether it
 * is called on the stack of a running operation (cbk_core_on_kit_stack) and
 * counts a violation when it is not one of the functions allowed there
 * (cbkGlue.h); fake_violations() answers the count, fake_last_violation()
 * the name of the last one.  Protocol errors (an oop that is not an object
 * of this file, a store into an immutable object or a non-pointers one,
 * floatObjectOf of a value that needs a box, answering after failing, ...)
 * are counted by fake_protocol_errors(). */
#ifndef CBK_FAKEVM_H
#define CBK_FAKEVM_H

#include <stddef.h>
#include <stdint.h>

/* kittest.c includes sqConfig.h before this header; the macOS and Windows
 * sqConfig.h refuse a second inclusion (SQ_CONFIG_DONE) */
#ifndef SQ_CONFIG_DONE
# include "sqConfig.h"
#endif
#include "virtualMachine.h"

extern sqInt fakeNil, fakeTrue, fakeFalse;
extern sqInt fakeArray, fakeByteString, fakeByteSymbol, fakeWideString, fakeWideSymbol, fakeByteArray;
extern sqInt fakeWordArray, fakeFloat, fakeLargePositiveInteger, fakeLargeNegativeInteger, fakeOpClass, fakeFraction;

struct VirtualMachine *fake_init(void);

sqInt fake_int(sqInt value);
int fake_is_int(sqInt oop);
sqInt fake_int_value(sqInt oop);
sqInt fake_character(uint32_t code);
sqInt fake_small_float(double d);

/* A new instance of cls with size units (slots, words, bytes) */
sqInt fake_new(sqInt cls, size_t size);
sqInt fake_bytes(sqInt cls, const void *bytes, size_t n);
sqInt fake_words(sqInt cls, const uint32_t *words, size_t n);
sqInt fake_array(const sqInt *oops, size_t n);
sqInt fake_boxed_float(double d);
sqInt fake_large(uint64_t magnitude, int negative, size_t bytes);
sqInt fake_forwarder(void);
/* A CallbackKitOperation: 11 nil slots, id 0, sequence slots 0, wideProto
   an empty WideString */
sqInt fake_op(void);

int fake_is_object(sqInt oop);
sqInt fake_class_of(sqInt oop);
const char *fake_class_name(sqInt cls);
size_t fake_size(sqInt oop);
void *fake_body(sqInt oop);
sqInt fake_slot(sqInt oop, size_t i);
void fake_set_slot(sqInt oop, size_t i, sqInt value);
void fake_set_immutable(sqInt oop, int immutable);
int fake_is_float(sqInt oop);
double fake_float_value(sqInt oop);
/* An Integer of int64 into *v: 1, else 0 */
int fake_int64(sqInt oop, int64_t *v);

/* Allocations allowed before instantiateClassindexableSize fails with
   PrimErrNoMemory (-1: no limit) */
void fake_set_budget(long allowed);

typedef struct {
	sqInt code;		/* primFailCode after the call */
	int returned;
	sqInt value;
	int allocations;
} FakeAnswer;

/* Runs primitive with nargs arguments (the first first) */
FakeAnswer fake_call(sqInt (*primitive)(void), int nargs, const sqInt *args);

int fake_violations(void);
const char *fake_last_violation(void);
int fake_protocol_errors(void);
const char *fake_last_error(void);

#endif
