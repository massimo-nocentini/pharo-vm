/* spur64_types.h - Real Spur64 object layout, StackInterpreter StackPage frame
 *                  layout, and LLVM-IR Pass 1 hot-state bridge ABI.
 *
 * Shared between:
 *   - src/llvmir/src/bytecodes.c      (canonical C DSL -> clang -emit-llvm)
 *   - src/llvmir/src/runtime_bridge.inc (included in interp_llvmir.c, verified
 *                                       against generated interp.c via _Static_assert)
 *   - llvm.st LLVMPass1NativeCompiler / LLVMPass1WasmCompiler (LLVM IR Pass 1 lowering)
 */
#ifndef PHARO_LLVMIR_SPUR64_TYPES_H
#define PHARO_LLVMIR_SPUR64_TYPES_H

#include <stdint.h>
#include <stddef.h>

typedef int64_t  Oop;
typedef uint64_t UOop;

/* =========================================================================
 * Spur64 Tag & Header Constants (checked via _Static_assert in runtime_bridge.inc)
 * ========================================================================= */
#define SPUR_BYTES_PER_WORD          8
#define SPUR_BASE_HEADER_SIZE        8
#define SPUR_TAG_MASK                7ULL
#define SPUR_NUM_TAG_BITS            3
#define SPUR_SMI_TAG                 1ULL
#define SPUR_CHAR_TAG                2ULL
#define SPUR_SFLOAT_TAG              4ULL

#define SPUR_SFLOAT_EXP_OFFSET       896ULL
#define SPUR_SFLOAT_MANTISSA_BITS    52

#define SPUR_CLASS_INDEX_MASK        0x3FFFFFU
#define SPUR_FWD_PUN                 8U
#define SPUR_FWD_MASK                (SPUR_CLASS_INDEX_MASK - SPUR_FWD_PUN) /* 0x3FFFF7 */
#define SPUR_IMMUTABLE_BIT           (1U << 23)
#define SPUR_FORMAT_SHIFT            24
#define SPUR_FORMAT_MASK             0x1FU
#define SPUR_REMEMBERED_BIT          (1U << 29)
#define SPUR_NUM_SLOTS_SHIFT         56
#define SPUR_NUM_SLOTS_MASK          0xFFU

#define SPUR_FMT_INDEXABLE_PTRS      3U
#define SPUR_FMT_WEAK_ARRAY          4U
#define SPUR_FMT_FIRST_BYTE          16U
#define SPUR_FMT_FIRST_METHOD        24U

#define SPUR_CLASS_TABLE_MAJOR_SHIFT 10
#define SPUR_CLASS_TABLE_MINOR_MASK  1023U

#define SPUR_CLASS_FLOAT_IDX         34U
#define SPUR_CLASS_CONTEXT_IDX       36U
#define SPUR_CLASS_FULL_CLOSURE_IDX  38U
#define SPUR_CLASS_BYTEARRAY_IDX     50U
#define SPUR_CLASS_ARRAY_IDX         51U
#define SPUR_CLASS_BYTESTRING_IDX    52U

#define SPUR_CLASS_POINT_SPL_IDX     12
#define SPUR_SPECIAL_SELECTORS_IDX   23
#define SPUR_CLASS_FLOAT32ARRAY_SPL_IDX 31
#define SPUR_CLASS_FLOAT64ARRAY_SPL_IDX 32
#define SPUR_MAX_QUICK_PRIM_INDEX    519

#define SPUR_METHOD_HAS_PRIM_FLAG    0x80000ULL
#define SPUR_METHOD_NUMLITS_MASK     0x7FFFULL
#define SPUR_METHOD_ARG_SHIFT        27
#define SPUR_METHOD_TEMP_SHIFT       21

#define SPUR_PERM_SPACE_START        0x20000000000ULL

/* =========================================================================
 * Real StackInterpreter StackPage Frame Offsets (stack grows down)
 * ========================================================================= */
#define SPUR_FOX_CALLER_IP           8
#define SPUR_FOX_SAVED_FP            0
#define SPUR_FOX_METHOD              (-8)
#define SPUR_FOX_THIS_CONTEXT        (-16)
#define SPUR_FOX_IFRAME_FLAGS        (-24)
#define SPUR_FOX_IF_RECEIVER         (-32)

/* =========================================================================
 * Enlarged MethodCache (4096 entries x 8 words = 64 B/entry) & AtCache (64 entries)
 * ========================================================================= */
#define LLVMIR_MC_ENTRIES            4096U
#define LLVMIR_MC_ENTRY_SIZE         8U
#define LLVMIR_MC_MASK               ((LLVMIR_MC_ENTRIES - 1U) * LLVMIR_MC_ENTRY_SIZE) /* 0x7FF8 */
#define LLVMIR_MC_SIZE               (LLVMIR_MC_ENTRIES * LLVMIR_MC_ENTRY_SIZE)

#define LLVMIR_AC_ENTRIES            64U
#define LLVMIR_AC_PUT_BASE           256U /* 64 * 4 sqInt slots */
#define LLVMIR_AC_MASK               252U /* (64 - 1) * 4 = 0xFC */
#define LLVMIR_AC_TOTAL_SIZE         512U

/* MethodCache word offsets inside a 64-byte entry (byte offsets from entry base) */
#define LLVMIR_MC_OFF_SELECTOR       8
#define LLVMIR_MC_OFF_CLASS          16
#define LLVMIR_MC_OFF_METHOD         24
#define LLVMIR_MC_OFF_PRIMFN         32
#define LLVMIR_MC_OFF_IPOFFSET       40  /* uint32_t: offset to first bytecode (hd & 0x3FFF8) + 16 */
#define LLVMIR_MC_OFF_NUMNILS        44  /* uint32_t: numTemps - numArgs, or 255 if hasPrimitive/non-method */
#define LLVMIR_MC_OFF_FLAGS          48  /* uint32_t: 1 + (numArgs << 8) */
#define LLVMIR_MC_OFF_HITCOUNT       52  /* int32_t:  Pass 2 lazy tier-up countdown */
#define LLVMIR_MC_OFF_JITENTRY       56  /* void *:   Pass 2 JIT native entry (or NULL) */

/* =========================================================================
 * Pass 2 Copy-and-Patch JIT Structures (4-way PIC, ReturnMap, MethodTable)
 * ========================================================================= */
#define LLVMIR_PIC_WAYS              4U
#define LLVMIR_PIC_META_QUICK        254U
#define LLVMIR_RETMAP_BITS           17U
#define LLVMIR_RETMAP_SIZE           (1U << LLVMIR_RETMAP_BITS) /* 131072 entries = 2 MB */
#define LLVMIR_RETMAP_MASK           (LLVMIR_RETMAP_SIZE - 1U)
#define LLVMIR_JIT_MTBL_BITS         14U
#define LLVMIR_JIT_MTBL_SIZE         (1U << LLVMIR_JIT_MTBL_BITS) /* 16384 entries = 256 KB */
#define LLVMIR_JIT_MTBL_MASK         (LLVMIR_JIT_MTBL_SIZE - 1U)
#define LLVMIR_BLK_CNT_SIZE          4096U
#define LLVMIR_BLK_CNT_MASK          (LLVMIR_BLK_CNT_SIZE - 1U)
#define LLVMIR_JIT_THRESHOLD         16

typedef struct LLVMIRPicSlot {
    uint32_t class_tag;      /*  0: 0 = empty; Spur classIndex (1..0x3FFFFF) */
    uint32_t meta;           /*  4: [0..7]=numNils (254=quickPrim), [8..15]=nargs, [16..31]=ipOff/qPrim */
    Oop      callee_method;  /*  8: callee CompiledMethod oop */
    void    *target_entry;   /* 16: JIT native entry or RSB prim/block/quick stub */
    uint64_t reserved;       /* 24: pad to 32 bytes (4 slots = 2 cache lines) */
} LLVMIRPicSlot;

typedef struct LLVMIRPic {
    LLVMIRPicSlot ways[LLVMIR_PIC_WAYS]; /* 128 bytes */
} LLVMIRPic;

typedef struct LLVMIRRetMapEntry {
    char    *caller_ip;      /*  0: exact FoxCallerSavedIP */
    void    *resume_pc;      /*  8: native JIT resume address (expects State 1, %tos = retVal) */
} LLVMIRRetMapEntry;

typedef struct LLVMIRJitMtblEntry {
    Oop      method;         /*  0: CompiledMethod / CompiledBlock oop */
    void    *code;           /*  8: JIT native entry */
} LLVMIRJitMtblEntry;

#ifdef LLVM_IR_AOT
/* =========================================================================
 * Pass 3 Offline Whole-Method AOT Table Entry (exported from aot_pass3.o)
 * ========================================================================= */
typedef struct LLVMIRAotEntry {
    uint64_t       hash;        /*  0: FNV-1a 64-bit hash of (header_oop, bc_len, bc_bytes) */
    uint64_t       header_oop;  /*  8: exact Spur64 method header oop at m+8 */
    uint32_t       bc_len;      /* 16: exact bytecode byte length (excluding 5-byte Pharo trailer) */
    uint32_t       flags;       /* 20: bit 0 = has OSR loop targets */
    const uint8_t *bc_bytes;    /* 24: exact bytecode bytes for memcmp verification */
    void          *aot_fn;      /* 32: ccc AOT function pointer */
    void          *jit_e0;      /* 40: optional VM-CC Entry-0 wrapper (when LLVM_IR_JIT=1) */
} LLVMIRAotEntry;

/* Mutable chunked AOT registry slot (64 bytes = 1 cache line, e at offset 0).
 * 256 chunks x 256 slots = 65,536 total slots (16-bit usable indices 0..65535),
 * stored inside the 24-bit aidx field (LLVMIR_AOT_W13_IDX_MASK) of w[13]. */
#define LLVMIR_AOT_MAX_CHUNKS        256U
#define LLVMIR_AOT_CHUNK_SHIFT       8U
#define LLVMIR_AOT_CHUNK_SIZE        256U
#define LLVMIR_AOT_CHUNK_MASK        255U
#define LLVMIR_AOT_MAX_SLOTS         (LLVMIR_AOT_MAX_CHUNKS * LLVMIR_AOT_CHUNK_SIZE)
#define LLVMIR_AOT_MAX_BCLEN_CAP     4096U

/* Hybrid w[13] bit layout: bit31=AOT flag, bits[24..30]=7-bit countdown,
 * bits[0..23]=24-bit aidx field (usable indices 0..65535 for 256x256 chunk table). */
#define LLVMIR_AOT_W13_FLAG          0x80000000U
#define LLVMIR_AOT_TIERUP_COUNT      32U          /* calls of an AOT method before Pass 2 compiles it */
#define LLVMIR_AOT_W13_CNT_SHIFT     24U
#define LLVMIR_AOT_W13_CNT_MASK      0x7F000000U
#define LLVMIR_AOT_W13_IDX_MASK      0x00FFFFFFU

#if defined(__cplusplus)
static_assert(LLVMIR_AOT_MAX_SLOTS <= 65536U && (LLVMIR_AOT_MAX_SLOTS - 1U) <= LLVMIR_AOT_W13_IDX_MASK,
              "AOT slot cap must fit 256x256 chunk table and w[13] index mask");
#else
_Static_assert(LLVMIR_AOT_MAX_SLOTS <= 65536U && (LLVMIR_AOT_MAX_SLOTS - 1U) <= LLVMIR_AOT_W13_IDX_MASK,
               "AOT slot cap must fit 256x256 chunk table and w[13] index mask");
#endif

typedef struct LLVMIRAotSlot {
    LLVMIRAotEntry e;           /*  0..47: exact AOT entry (aot_fn at +32, jit_e0 at +40) */
    uint32_t       state;       /* 48: LLVMIR_AOT_SLOT_{EMPTY,STATIC,LIVE,RETIRED} */
    uint32_t       unit;        /* 52: 0 for static, >0 for dynamic ORC unit id */
    uint64_t       hits;        /* 56: dispatch counter */
} LLVMIRAotSlot;
#endif

/* AtCache word offsets (byte offsets from entry base) */
#define LLVMIR_AC_OFF_OOP            8
#define LLVMIR_AC_OFF_SIZE           16
#define LLVMIR_AC_OFF_FMT            24
#define LLVMIR_AC_OFF_FIXED          32

/* =========================================================================
 * Spur64 Immediate & Header Helpers
 * ========================================================================= */
#define OOP_IS_PTR(o)        (((UOop)(o) & SPUR_TAG_MASK) == 0ULL)
/* In Spur64, valid tags are 0=ptr, 1=SmallInt, 2=Char, 4=SmallFloat: bit 0 uniquely identifies SmallInt */
#define OOP_IS_SMI(o)        (((UOop)(o) & SPUR_SMI_TAG) != 0ULL)
#define OOP_IS_CHAR(o)       (((UOop)(o) & SPUR_TAG_MASK) == SPUR_CHAR_TAG)
#define OOP_IS_SFLOAT(o)     (((UOop)(o) & SPUR_TAG_MASK) == SPUR_SFLOAT_TAG)
#define SMI_FROM(v)          ((Oop)(((UOop)(int64_t)(v) << 3) | SPUR_SMI_TAG))
#define SMI_VAL(o)           ((int64_t)(o) >> 3)
#define CHAR_FROM(v)         ((Oop)(((UOop)(uint64_t)(v) << 3) | SPUR_CHAR_TAG))

/* Spur64 SmallFloat64 decode (exact match to Spur64BitMemoryManager>>smallFloatValueOf:) */
static inline __attribute__((always_inline)) double spur64_sfloat_val(Oop oop) {
    uint64_t rot = (uint64_t)oop >> 3;
    double d;
    if (rot > 1ULL) {
        rot += (SPUR_SFLOAT_EXP_OFFSET << (SPUR_SFLOAT_MANTISSA_BITS + 1));
    }
    rot = (rot << 63) | (rot >> 1);
    __builtin_memcpy(&d, &rot, sizeof(d));
    return d;
}

/* =========================================================================
 * LLVMIRHotState - Compact cache-aligned bridge struct pinned in %vm (r13).
 *
 * Fixed offsets checked via _Static_assert in runtime_bridge.inc and matched
 * by llvm.st LLVMHotStateOffsets!
 * ========================================================================= */
typedef struct LLVMIRHotState {
    Oop       nilObj;               /*   0 */
    Oop       trueObj;              /*   8 */
    Oop       falseObj;             /*  16 */
    void     *methodCache;          /*  24 */
    void     *atCache;              /*  32 */
    char    **stackLimitPtr;        /*  40: &GIV(stackLimit) (heartbeat thread updates!) */
    Oop       hiddenRootsObj;       /*  48 */
    Oop       specialSelectorsOop;  /*  56: refreshed on every C return */
    uint64_t *freeStartPtr;         /*  64: &GIV(freeStart) */
    uint64_t *scavengeThreshPtr;    /*  72: &GIV(scavengeThreshold) */
    int64_t  *argumentCountPtr;     /*  80: &GIV(argumentCount) */
    uint64_t  spaceMaskToUse;       /*  88 */
    uint64_t  oldSpaceMask;         /*  96 */
    uint64_t  newSpaceMask;         /* 104 */
    uint64_t  newSpaceStart;        /* 112 */
    uint64_t  permSpaceStart;       /* 120 */
    int64_t   primFullClosureValue; /* 128 */
    int64_t   primClass;            /* 136 */
    int64_t   primIdentical;        /* 144 */
    int64_t   primNew;              /* 152 */
    int64_t   primAt;               /* 160 */
    int64_t   primStringAt;         /* 168 */
    int64_t   primAtPut;            /* 176 */
    int64_t   primStringAtPut;      /* 184 */
    /* Return state written by cold C runtime helpers before resuming ghccc */
    char     *out_ip;               /* 192 */
    char     *out_sp;               /* 200 */
    char     *out_fp;               /* 208 */
    Oop       out_method;           /* 216 */
    Oop       out_tos;              /* 224 */
    /* Shared hot inline-primitive / AOT verification state (all targets) */
    uint64_t  pointHeader;          /* 232: (2ULL<<56)|(1ULL<<24)|pointClassIdx, or 0 if invalid */
    int64_t   primMakePoint;        /* 240: &primitiveMakePoint */
    int64_t   primSize;             /* 248: &primitiveSize */
    int64_t   primNewWithArg;       /* 256: &primitiveNewWithArg */
    int64_t   primIdHash;           /* 264: &primitiveIdentityHash */
    int64_t   primFullClosureValueNoCS; /* 272: &primitiveFullClosureValueNoContextSwitch */
    uint32_t  aotFastFlags;         /* 280: verified AOT fast-path bitmask (cleared on epoch bump) */
    uint32_t  assocClassIdx;        /* 284: verified Association classIndex (0xFFFFFFFF if invalid) */
    uint32_t  cleanClosureClassIdx; /* 288: verified CleanBlockClosure classIndex (0 if none/invalid) */
    uint32_t  int32AtMatch;         /* 292: IntegerArray-like #at: header match (see LLVMIR_INT32_CLASS_MATCH), 0xFFFFFFFF if invalid */
#ifdef LLVM_IR_JIT
    /* Pass 2 Copy-and-Patch Baseline JIT runtime pointers & scratch */
    LLVMIRRetMapEntry  *retMap;         /* 296 */
    LLVMIRJitMtblEntry *jitMethodTable; /* 304 */
    uint64_t            jitScratch0;    /* 312 */
    void               *jitScratch1;    /* 320 */
    void               *jitOutEntry;    /* 328 */
    uint32_t           *blockCounters;  /* 336 */
    uint64_t            jitBaseRsp;     /* 344: exact VM-CC base stack pointer (rsp/sp) for hardware RSB call/ret */
    uint64_t            jitBaseLr;      /* 352: AArch64 saved x30 return address into trampoline (unused on x86-64) */
    /* Reflectivity-safe ClassIndex fast-path cache (0xFFFFFFFFU when invalidated!) */
    uint32_t            arrayAtClassIdx;        /* 360 */
    uint32_t            byteStringAtClassIdx;   /* 364 */
    uint32_t            byteArrayAtClassIdx;    /* 368 */
    uint32_t            arrayAtPutClassIdx;     /* 372 */
    uint32_t            byteStringAtPutClassIdx;/* 376 */
    uint32_t            byteArrayAtPutClassIdx; /* 380 */
    uint32_t           *eqIdentClasses;         /* 384: 256-entry direct-mapped #= -> == classTag table */
    uint32_t            byteSymbolEqClassIdx;   /* 392: verified ByteSymbol>>= classTag (0xFFFFFFFF if invalid) */
    uint32_t            byteArraySizeClassIdx;  /* 396: verified ByteArray>>size classTag (0xFFFFFFFF if invalid) */
    uint32_t            charEqIsIdent;          /* 400: 1 if Character>>= verified as prim 110 */
    uint32_t            int32AtPutMatch;        /* 404: same for #at:put: */
    void               *jitMegaCache;           /* 408: 4096-entry x 32B unified megamorphic send cache */
#endif
#ifdef LLVM_IR_AOT
    /* Pass 3 Offline Whole-Method AOT runtime state (296/304/312 without JIT, 416/424/432 with JIT) */
    void               *aotOutEntry;
    uint64_t           *aotEpochPtr;
    uint32_t            aotOutPc;
    uint32_t            aotPad;
    /* Reflectivity-safe verified exact classIndex slots (0xFFFFFFFF if redefined/invalid) */
    uint32_t            aotArrayClassIdx;       /* 320 without JIT, 440 with JIT */
    uint32_t            aotByteArrayClassIdx;   /* 324 without JIT, 444 with JIT */
    uint32_t            aotByteStringClassIdx;  /* 328 without JIT, 448 with JIT */
    uint32_t            aotClassPad;            /* 332 without JIT, 452 with JIT */
    uint32_t            aotFloat32ArrayClassIdx;/* 336 without JIT, 456 with JIT */
    uint32_t            aotFloat64ArrayClassIdx;/* 340 without JIT, 460 with JIT */
    uint32_t            aotWordArrayClassIdx;   /* 344 without JIT, 464 with JIT */
    uint32_t            aotSelFlags;            /* 348 without JIT, 468 with JIT */
    int64_t             primBitXor;             /* 352 without JIT, 472 with JIT */
    int64_t             primAsFloat;            /* 360 without JIT, 480 with JIT */
    int64_t             primSmallFloatSqrt;     /* 368 without JIT, 488 with JIT */
    int64_t             primIntegerAt;          /* 376 without JIT, 496 with JIT */
    int64_t             primIntegerAtPut;       /* 384 without JIT, 504 with JIT */
    uint64_t            aotOutEpoch;            /* 392 without JIT, 512 with JIT: g_aot_epoch when aotOutEntry was set */
#endif
} LLVMIRHotState;

#endif /* PHARO_LLVMIR_SPUR64_TYPES_H */
