/* zip-fuzz.c - the primitives of plugins/ZipPlugin/src/common/ZipPlugin.c on random receivers and
 * arguments, under AddressSanitizer and UndefinedBehaviorSanitizer (built and run by zip-fuzz.sh).
 * The objects are heap blocks of their exact size, so that a read or a write past one is reported;
 * the proxy functions abort on an index that the VM would not check (fetchPointer:ofObject: past the
 * slots, a store into a read-only object).  Inflate gets random tables, sources and variables;
 * deflate mostly states that the Smalltalk code can make (Pharo 12 and 15 layouts, the length codes
 * of either), with some variables out of range; the encoder random trees and streams; CRC-32,
 * Adler-32 and the hash tables random ranges and values.  It prints how many calls each primitive
 * answered and refused.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define SQUEAK_BUILTIN_PLUGIN 1
#include "ZipPlugin.c"
struct VirtualMachine *interpreterProxy;

typedef struct {
	int fmt;          /* 0 pointers, 1 words, 2 bytes */
	sqInt n;          /* slots, words or bytes */
	sqInt *ptrs;
	void *data;
	int ro;
	sqInt cls;
	sqInt instSize;   /* of a class */
} Obj;

#define MAXOBJ 200000
static Obj objs[MAXOBJ];
static int nobj;
#define OOP(i) (((sqInt)(i) + 1) << 3)
#define IDX(o) ((int)(((o) >> 3) - 1))
#define INT(v) ((sqInt)(((usqInt)(sqInt)(v) << 3) | 1))
#define ISINT(o) ((o) & 1)
#define INTVAL(o) ((o) >> 3)
#define MAXSMALL (((sqInt)1 << 60) - 1)
#define MINSMALL (-((sqInt)1 << 60))

static void die(const char *what) { fprintf(stderr, "fuzz: %s\n", what); abort(); }
static Obj *O(sqInt oop) {
	if (ISINT(oop) || oop == 0) die("not an object");
	int i = IDX(oop);
	if (i < 0 || i >= nobj) die("bad oop");
	return &objs[i];
}
static sqInt newObj(int fmt, sqInt n, sqInt cls) {
	if (nobj >= MAXOBJ) die("too many objects");
	Obj *o = &objs[nobj];
	memset(o, 0, sizeof *o);
	o->fmt = fmt; o->n = n; o->cls = cls;
	if (fmt == 0) { o->ptrs = malloc(n * sizeof(sqInt) + (n == 0)); for (sqInt i = 0; i < n; i++) o->ptrs[i] = OOP(0); }
	else if (fmt == 1) { o->data = malloc(n * 4); memset(o->data, 0, n * 4); }
	else { o->data = malloc(n); memset(o->data, 0, n); }
	return OOP(nobj++);
}
static void freeAll(int from) {
	for (int i = from; i < nobj; i++) { free(objs[i].ptrs); free(objs[i].data); }
	nobj = from;
}

/* the stack and the state of the primitive */
static sqInt stack[16]; static int sp; static int nargs; static sqInt failFlag; static sqInt curMethod;
static sqInt nilOop, classSmallInteger, classCompiledMethod;

sqInt byteSizeOf(sqInt oop) { if (ISINT(oop)) return 0; Obj *o = O(oop); return o->fmt == 2 ? o->n : o->fmt == 1 ? o->n * 4 : o->n * 8; }
sqInt failed(void) { return failFlag != 0; }
sqInt fetchClassOf(sqInt oop) { return ISINT(oop) ? classSmallInteger : O(oop)->cls; }
sqInt fetchPointerofObject(sqInt index, sqInt oop) {
	Obj *o = O(oop);
	if (o->fmt != 0 || index < 0 || index >= o->n) die("fetchPointer:ofObject: past the slots");
	return o->ptrs[index];
}
sqInt fetchIntegerofObject(sqInt index, sqInt oop) {
	sqInt v = fetchPointerofObject(index, oop);
	if (!ISINT(v)) { failFlag = 1; return 0; }
	return INTVAL(v);
}
void *firstIndexableField(sqInt oop) { Obj *o = O(oop); if (o->fmt == 0) die("firstIndexableField of pointers"); return o->data; }
sqInt instanceSizeOf(sqInt cls) { return O(cls)->instSize; }
sqInt isBytes(sqInt oop) { return !ISINT(oop) && O(oop)->fmt == 2; }
sqInt isOopImmutable(sqInt oop) { return !ISINT(oop) && O(oop)->ro; }
sqInt isPointers(sqInt oop) { return !ISINT(oop) && O(oop)->fmt == 0; }
sqInt isWords(sqInt oop) { return !ISINT(oop) && O(oop)->fmt == 1; }
sqInt literalCountOf(sqInt m) { return O(m)->n; }
sqInt literalofMethod(sqInt i, sqInt m) { if (i < 0 || i >= O(m)->n) die("literal past the method"); return O(m)->ptrs[i]; }
sqInt methodArgumentCount(void) { return nargs; }
sqInt nilObject(void) { return nilOop; }
sqInt pop(sqInt n) { sp -= n; if (sp < -1) die("pop"); return 0; }
void popthenPush(sqInt n, sqInt oop) { pop(n); stack[++sp] = oop; }
sqInt positive32BitIntegerFor(unsigned int v) { return INT(v); }
unsigned int positive32BitValueOf(sqInt oop) { if (!ISINT(oop) || INTVAL(oop) < 0 || INTVAL(oop) > 0xFFFFFFFFLL) { failFlag = 1; return 0; } return (unsigned int)INTVAL(oop); }
sqInt primitiveFail(void) { if (!failFlag) failFlag = 1; return 0; }
sqInt primitiveFailFor(sqInt c) { failFlag = c; return 0; }
sqInt primitiveMethod(void) { return curMethod; }
sqInt pushBool(sqInt b) { stack[++sp] = INT(b ? 1 : 0); return 0; }
sqInt pushInteger(sqInt v) { stack[++sp] = INT(v); return 0; }
sqInt slotSizeOf(sqInt oop) { if (ISINT(oop)) return 0; return O(oop)->n; }
sqInt stackValue(sqInt off) { if (off < 0 || off > sp) die("stackValue"); return stack[sp - off]; }
sqInt stackIntegerValue(sqInt off) { sqInt v = stackValue(off); if (!ISINT(v)) { failFlag = 1; return 0; } return INTVAL(v); }
sqInt stackObjectValue(sqInt off) { sqInt v = stackValue(off); if (ISINT(v)) { failFlag = 1; return 0; } return v; }
sqInt storeIntegerofObjectwithValue(sqInt index, sqInt oop, sqInt v) {
	Obj *o = O(oop);
	if (o->fmt != 0 || index < 0 || index >= o->n) die("storeInteger:ofObject: past the slots");
	if (o->ro) die("store into a read-only object");
	if (v > MAXSMALL || v < MINSMALL) { failFlag = 1; return 0; }
	o->ptrs[index] = INT(v);
	return v;
}
sqInt superclassOf(sqInt cls) { return O(cls)->ptrs[0]; }

/* random numbers (xorshift64*) */
static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27; return rs * 2685821657736338717ULL; }
static sqInt rn(sqInt n) { return n <= 0 ? 0 : (sqInt)(rnd() % (uint64_t)n); }
static int chance(int percent) { return rn(100) < percent; }
static sqInt pick(sqInt lo, sqInt hi) { return lo + rn(hi - lo + 1); }
static sqInt wild(void) {
	switch (rn(6)) {
	case 0: return -pick(1, 5);
	case 1: return pick(0, 70000);
	case 2: return (sqInt)1 << pick(30, 59);
	case 3: return -((sqInt)1 << pick(30, 59));
	default: return pick(0, 40);
	}
}

static sqInt newClass(sqInt superclass, sqInt instSize) {
	sqInt c = newObj(0, 3, nilOop);
	O(c)->ptrs[0] = superclass; O(c)->instSize = instSize;
	return c;
}
static sqInt bytesOf(sqInt n, int fill) { sqInt b = newObj(2, n, nilOop); unsigned char *p = O(b)->data; for (sqInt i = 0; i < n; i++) p[i] = fill ? rn(256) : 0; return b; }
static sqInt wordsOf(sqInt n) { return newObj(1, n, nilOop); }
static unsigned int *W(sqInt o) { return O(o)->data; }
static void setUp(void) {
	nobj = 0;
	nilOop = newObj(0, 0, 0);
	O(nilOop)->cls = nilOop;
	classSmallInteger = newObj(0, 3, nilOop);
	classCompiledMethod = newObj(0, 3, nilOop);
}
static void call(sqInt rcvr, int n, sqInt *args, sqInt method) {
	sp = -1; stack[++sp] = rcvr;
	for (int i = 0; i < n; i++) stack[++sp] = args[i];
	nargs = n; failFlag = 0; curMethod = method;
}

static long ok[8], refused[8];

/* inflate: FastInflateStream < InflateStream (13) < ReadStream (3) */
static sqInt randomTable(void) {
	sqInt n = chance(10) ? 0 : chance(70) ? pick(1, 40) : pick(300, 700);
	sqInt t = wordsOf(n);
	unsigned int *w = n ? W(t) : NULL;
	for (sqInt i = 0; i < n; i++) {
		switch (rn(8)) {
		case 0: w[i] = rn(256); break;
		case 1: w[i] = 256; break;
		case 2: w[i] = ((unsigned)pick(0, 20) << 16) | (unsigned)pick(0, 300); break;
		case 3: w[i] = ((unsigned)pick(1, 20) << 24) | (unsigned)pick(0, n + 5); break;
		case 4: w[i] = (unsigned)rnd(); break;
		default: w[i] = ((unsigned)pick(0, 14) << 16) | (unsigned)pick(0, 40000); break;
		}
	}
	if (n) w[0] = ((unsigned)pick(0, 18) << 24) | 2;
	if (chance(5)) O(t)->ro = 1;
	return t;
}
static void fuzzInflate(sqInt classes[]) {
	sqInt cls = classes[0];
	sqInt rcvr = newObj(0, chance(3) ? pick(0, 12) : 13, cls);
	sqInt csize = chance(5) ? 0 : pick(1, 400);
	sqInt coll = chance(3) ? wordsOf(csize) : bytesOf(csize, 1);
	sqInt ssize = pick(0, 80);
	sqInt src = chance(3) ? wordsOf(ssize) : bytesOf(ssize, 1);
	O(coll)->ro = chance(3);
	O(rcvr)->ro = chance(2);
	sqInt *p = O(rcvr)->ptrs; sqInt n = O(rcvr)->n;
	sqInt vals[13] = { coll, INT(0), INT(chance(80) ? pick(0, csize) : wild()), INT(pick(0, 7)),
		INT(chance(80) ? pick(0, 255) : wild()), INT(chance(80) ? pick(0, 8) : wild()), src,
		INT(chance(80) ? pick(0, ssize) : wild()), INT(chance(80) ? pick(0, ssize + 3) : wild()),
		nilOop, nilOop, nilOop, INT(0) };
	int sane = chance(70);
	for (sqInt i = 0; i < n; i++) p[i] = sane || chance(80) ? vals[i] : INT(wild());
	sqInt args[2] = { randomTable(), randomTable() };
	if (chance(2)) args[0] = INT(3);
	call(rcvr, 2, args, OOP(0));
	primitiveInflateDecompressBlock();
	if (failed()) refused[0]++; else ok[0]++;
}

/* deflate: ZipWriteStream (19 or 20) < DeflateStream (9 or 10) < WriteStream (4) */
static sqInt lengthCodesMethod(int code258, int corrupt) {
	sqInt table = wordsOf(256);
	for (int i = 0; i < 256; i++) W(table)[i] = zipMatchLengthCodes[i];
	W(table)[255] = code258;
	if (corrupt) W(table)[rn(256)] = rnd();
	sqInt var = newObj(0, 4, nilOop);
	O(var)->ptrs[1] = chance(3) ? INT(5) : table;
	sqInt m = newObj(0, pick(0, 6), classCompiledMethod);
	for (sqInt i = 0; i < O(m)->n; i++) O(m)->ptrs[i] = chance(30) ? INT(i) : chance(30) ? var : nilOop;
	if (O(m)->n) O(m)->ptrs[rn(O(m)->n)] = var;
	return m;
}
static sqInt deflateClass(sqInt writeStream, int p15, sqInt method) {
	sqInt deflate = newClass(writeStream, p15 ? 10 : 9);
	sqInt zip = newClass(deflate, p15 ? 20 : 19);
	/* the method dictionary of ZipWriteStream: tally, array, then the selectors */
	sqInt md = newObj(0, 2 + 4, nilOop);
	sqInt arr = newObj(0, 4, nilOop);
	O(md)->ptrs[1] = arr;
	int at = rn(4);
	sqInt sel = bytesOf(21, 0); memcpy(O(sel)->data, "encodeMatch:distance:", 21);
	O(md)->ptrs[2 + at] = chance(95) ? sel : bytesOf(21, 1);
	O(arr)->ptrs[at] = method;
	O(zip)->ptrs[1] = md;
	return zip;
}
static void fuzzDeflate(sqInt writeStream) {
	int p15 = chance(50), valid = chance(70);
	sqInt method = lengthCodesMethod(chance(50) ? 284 : 285, chance(5));
	sqInt cls = deflateClass(writeStream, p15, method);
	sqInt base = p15 ? 10 : 9;
	sqInt rcvr = newObj(0, valid ? base + 10 : pick(0, base + 10), cls);
	sqInt csize = valid ? 65536 : pick(0, 70000);
	sqInt coll = bytesOf(csize, 0);
	unsigned char *c = O(coll)->data;
	/* data with repetitions, so that there are matches up to 258 bytes */
	for (sqInt i = 0; i < csize; i++) c[i] = chance(60) && i > 300 ? c[i - pick(1, 300)] : chance(20) ? 0 : rn(256);
	sqInt pos = valid ? pick(300, csize) : wild();
	sqInt blockPos = valid ? pick(0, pos > 300 ? pos - 300 : 0) : wild();
	sqInt head = wordsOf(chance(97) ? 32768 : pick(0, 40000)), tail = wordsOf(chance(97) ? 32768 : pick(0, 40000));
	for (sqInt i = 0; i < O(head)->n; i++) W(head)[i] = valid && blockPos > 0 ? (chance(50) ? 0 : rn(blockPos)) : rnd() % 70000;
	for (sqInt i = 0; i < O(tail)->n; i++) W(tail)[i] = valid && blockPos > 0 ? (chance(50) ? 0 : rn(blockPos)) : rnd() % 70000;
	sqInt litSize = valid ? 32768 : pick(0, 40000);
	sqInt literals = chance(97) ? bytesOf(litSize, 0) : wordsOf(litSize);
	sqInt distances = wordsOf(chance(97) ? 32768 : pick(0, 40000));
	sqInt litFreq = wordsOf(chance(97) ? 286 : pick(0, 300)), distFreq = wordsOf(chance(97) ? 30 : pick(0, 40));
	sqInt litCount = valid ? pick(0, litSize - 1) : wild();
	sqInt vals[20];
	sqInt i = 0;
	vals[i++] = coll; vals[i++] = INT(pos); vals[i++] = INT(pos); vals[i++] = INT(csize);
	vals[i++] = head; vals[i++] = tail; vals[i++] = INT(valid ? rn(32768) : wild()); vals[i++] = INT(blockPos); vals[i++] = INT(0);
	if (p15) vals[i++] = INT(9);
	vals[i++] = literals; vals[i++] = distances; vals[i++] = litFreq; vals[i++] = distFreq;
	vals[i++] = INT(litCount); vals[i++] = INT(valid ? rn(litCount + 1) : wild());
	while (i < 20) vals[i++] = nilOop;
	for (sqInt k = 0; k < O(rcvr)->n; k++) O(rcvr)->ptrs[k] = valid ? vals[k] : (chance(10) ? INT(wild()) : vals[k]);
	if (chance(3) && O(rcvr)->n > base + 1) O(rcvr)->ptrs[base + 1] = tail;   /* distances are the hash tail */
	O(head)->ro = chance(2); O(literals)->ro = chance(2); O(rcvr)->ro = chance(2);
	sqInt lastIndex = valid ? (pos - 1 < csize - 260 ? pos - 1 : csize - 260) : wild();
	sqInt args[3] = { INT(lastIndex), INT(chance(90) ? pick(1, 4096) : wild()), INT(chance(90) ? pick(3, 258) : wild()) };
	call(rcvr, 3, args, newObj(0, 0, classCompiledMethod));   /* the method of the primitive: a CompiledMethod */
	primitiveDeflateBlock();
	if (failed()) refused[1]++; else ok[1]++;
}

/* the block encoder: ZipEncoder (7) < WriteStream (4) */
static sqInt tree(sqInt n) {
	sqInt t = newObj(0, 3, nilOop);
	sqInt bl = wordsOf(n), codes = wordsOf(chance(97) ? n : pick(0, n + 3));
	for (sqInt i = 0; i < n; i++) W(bl)[i] = chance(95) ? pick(0, 15) : pick(0, 40);
	for (sqInt i = 0; i < O(codes)->n; i++) W(codes)[i] = chance(90) && i < n && W(bl)[i] < 31 ? rn((sqInt)1 << W(bl)[i]) : (unsigned)rnd();
	O(t)->ptrs[0] = bl; O(t)->ptrs[1] = codes;
	return t;
}
static void fuzzEncoder(sqInt writeStream) {
	sqInt cls = newClass(writeStream, 7);
	sqInt rcvr = newObj(0, chance(97) ? 7 : pick(0, 7), cls);
	sqInt coll = bytesOf(pick(0, 300), 0);
	sqInt bitPos = chance(80) ? pick(0, 7) : chance(50) ? pick(0, 64) : wild();
	sqInt bitBuf = chance(80) && bitPos >= 0 && bitPos < 63 ? rn((sqInt)1 << bitPos) : wild();
	sqInt vals[7] = { coll, INT(chance(90) ? pick(0, O(coll)->n) : wild()), INT(0), INT(O(coll)->n), INT(bitBuf), INT(bitPos), nilOop };
	for (sqInt i = 0; i < O(rcvr)->n; i++) O(rcvr)->ptrs[i] = vals[i];
	sqInt n = pick(0, 400);
	sqInt lits = bytesOf(n, 1), dists = wordsOf(chance(95) ? n : rn(n + 1));
	for (sqInt i = 0; i < O(dists)->n; i++) W(dists)[i] = chance(60) ? 0 : chance(95) ? pick(1, 32768) : (unsigned)rnd();
	sqInt litStream = newObj(0, 3, nilOop), distStream = newObj(0, 3, nilOop);
	sqInt lp = chance(90) ? pick(0, n) : wild(), ll = chance(90) ? n : wild();
	O(litStream)->ptrs[0] = lits; O(litStream)->ptrs[1] = INT(lp); O(litStream)->ptrs[2] = INT(ll);
	O(distStream)->ptrs[0] = dists; O(distStream)->ptrs[1] = INT(chance(95) ? lp : wild()); O(distStream)->ptrs[2] = INT(chance(95) ? ll : wild());
	O(litStream)->ro = chance(2); O(coll)->ro = chance(2);
	sqInt args[4] = { litStream, distStream, tree(chance(90) ? 286 : pick(0, 300)), tree(chance(90) ? 30 : pick(0, 40)) };
	call(rcvr, 4, args, lengthCodesMethod(chance(50) ? 284 : 285, chance(5)));
	primitiveZipSendBlock();
	if (failed()) refused[2]++; else ok[2]++;
}

static void fuzzChecksums(void) {
	sqInt n = pick(0, 300);
	sqInt coll = chance(90) ? bytesOf(n, 1) : chance(50) ? wordsOf(n) : INT(5);
	sqInt start = chance(80) ? pick(-2, n + 2) : wild(), stop = chance(80) ? pick(-2, n + 2) : wild();
	sqInt args[4] = { INT(chance(90) ? (sqInt)(rnd() & 0xFFFFFFFF) : wild()), INT(start), INT(stop), coll };
	call(INT(0), 4, args, OOP(0));
	if (chance(50)) { primitiveUpdateGZipCrc32(); if (failed()) refused[3]++; else ok[3]++; }
	else { primitiveUpdateAdler32(); if (failed()) refused[4]++; else ok[4]++; }
	sqInt t = wordsOf(pick(0, 300));
	for (sqInt i = 0; i < O(t)->n; i++) W(t)[i] = (unsigned)rnd();
	O(t)->ro = chance(5);
	sqInt args2[2] = { chance(95) ? t : bytesOf(4, 0), INT(chance(80) ? pick(0, 1 << 20) : wild()) };
	call(INT(0), 2, args2, OOP(0));
	primitiveDeflateUpdateHashTable();
	if (failed()) refused[5]++; else ok[5]++;
}

int main(int argc, char **argv) {
	long iterations = argc > 1 ? atol(argv[1]) : 100000;
	rs = argc > 2 ? strtoull(argv[2], NULL, 10) : 88172645463325252ULL;
	for (long it = 0; it < iterations; it++) {
		setUp();
		sqInt readStream = newClass(nilOop, 3), inflate = newClass(readStream, 13), fast = newClass(inflate, 13);
		sqInt writeStream = newClass(newClass(nilOop, 3), 4);
		sqInt classes[1] = { chance(95) ? fast : newClass(nilOop, pick(0, 20)) };
		fuzzInflate(classes);
		if (it % 8 == 0) fuzzDeflate(writeStream);
		fuzzEncoder(writeStream);
		fuzzChecksums();
		freeAll(0);
	}
	const char *names[] = { "inflate", "deflate", "encoder", "crc32", "adler32", "hashTable" };
	for (int i = 0; i < 6; i++) printf("%-10s answered %8ld  refused %8ld\n", names[i], ok[i], refused[i]);
	return 0;
}
