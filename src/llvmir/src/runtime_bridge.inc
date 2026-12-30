/* runtime_bridge.inc - C-side bridge between Pharo's generated StackInterpreter
 *                      (interp_llvmir.c) and the LLVM-IR Pass 1 threaded
 *                      interpreter (interp_pass1.o).
 *
 * Included by LLVMInterpPreparer (`scripts/compile-aot-profile.sh --mode prepare-interp`)
 * directly into interp_llvmir.c just ahead of interpretGeneric().
 */
#include "spur64_types.h"
#include "llvmir_orc_abi.h"
#include "simd_prims.h"
#include <string.h>
#ifdef LLVM_IR_AOT
#include <stdio.h>
#include <stdlib.h>
#endif

/* =========================================================================
 * Compile-time ABI & Spur64 Layout Verification against generated interp.c
 * ========================================================================= */
#define LLVMIR_CHECK_IS(name, value) \
    _Static_assert((name) == (value), "LLVM-IR Pass 1 assumes " #name " == " #value)

LLVMIR_CHECK_IS(sizeof(sqInt), 8);
LLVMIR_CHECK_IS(sizeof(sqIntptr_t), 8);
LLVMIR_CHECK_IS(BytesPerWord, SPUR_BYTES_PER_WORD);
LLVMIR_CHECK_IS(BytesPerOop, SPUR_BYTES_PER_WORD);
LLVMIR_CHECK_IS(BaseHeaderSize, SPUR_BASE_HEADER_SIZE);
LLVMIR_CHECK_IS(VMBIGENDIAN, 0);
#if defined(BigEndianFloats) && (BigEndianFloats + 0)
#error "LLVM-IR Pass 3 AOT assumes native little-endian BoxedFloat64 layout"
#endif
LLVMIR_CHECK_IS(tagMask(), SPUR_TAG_MASK);
LLVMIR_CHECK_IS(numTagBits(), SPUR_NUM_TAG_BITS);
LLVMIR_CHECK_IS(smallIntegerTag(), SPUR_SMI_TAG);
LLVMIR_CHECK_IS(characterTag(), SPUR_CHAR_TAG);
LLVMIR_CHECK_IS(smallFloatTag(), SPUR_SFLOAT_TAG);
LLVMIR_CHECK_IS(smallFloatExponentOffset(), SPUR_SFLOAT_EXP_OFFSET);
LLVMIR_CHECK_IS(smallFloatMantissaBits(), SPUR_SFLOAT_MANTISSA_BITS);

LLVMIR_CHECK_IS(classIndexMask(), SPUR_CLASS_INDEX_MASK);
LLVMIR_CHECK_IS(identityHashHalfWordMask(), SPUR_CLASS_INDEX_MASK);
LLVMIR_CHECK_IS(isForwardedObjectClassIndexPun(), SPUR_FWD_PUN);
LLVMIR_CHECK_IS(immutableBitShift(), 23);
LLVMIR_CHECK_IS(formatShift(), SPUR_FORMAT_SHIFT);
LLVMIR_CHECK_IS(formatMask(), SPUR_FORMAT_MASK);
LLVMIR_CHECK_IS(rememberedBitShift(), 29);
LLVMIR_CHECK_IS(numSlotsFullShift(), SPUR_NUM_SLOTS_SHIFT);
LLVMIR_CHECK_IS(numSlotsMask(), SPUR_NUM_SLOTS_MASK);
LLVMIR_CHECK_IS(shiftForWord(), 3);
LLVMIR_CHECK_IS(indexablePointersFormat(), SPUR_FMT_INDEXABLE_PTRS);
LLVMIR_CHECK_IS(weakArrayFormat(), SPUR_FMT_WEAK_ARRAY);
LLVMIR_CHECK_IS(firstByteFormat(), SPUR_FMT_FIRST_BYTE);
LLVMIR_CHECK_IS(firstCompiledMethodFormat(), SPUR_FMT_FIRST_METHOD);
LLVMIR_CHECK_IS(firstLongFormat(), 10);
LLVMIR_CHECK_IS(firstShortFormat(), 12);
LLVMIR_CHECK_IS(sixtyFourBitIndexableFormat(), 9);
LLVMIR_CHECK_IS(classTableMajorIndexShift(), SPUR_CLASS_TABLE_MAJOR_SHIFT);
LLVMIR_CHECK_IS(IMMUTABILITY, 1);

LLVMIR_CHECK_IS(ClassPoint, SPUR_CLASS_POINT_SPL_IDX);
LLVMIR_CHECK_IS(ClassArray, 7);
LLVMIR_CHECK_IS(ClassByteArray, 26);
LLVMIR_CHECK_IS(ClassByteString, 6);
LLVMIR_CHECK_IS(SpecialSelectors, SPUR_SPECIAL_SELECTORS_IDX);
LLVMIR_CHECK_IS(ClassFloatCompactIndex, SPUR_CLASS_FLOAT_IDX);
LLVMIR_CHECK_IS(ClassMethodContextCompactIndex, SPUR_CLASS_CONTEXT_IDX);
LLVMIR_CHECK_IS(ClassFullBlockClosureCompactIndex, SPUR_CLASS_FULL_CLOSURE_IDX);
LLVMIR_CHECK_IS(ClassByteArrayCompactIndex, SPUR_CLASS_BYTEARRAY_IDX);
LLVMIR_CHECK_IS(ClassArrayCompactIndex, SPUR_CLASS_ARRAY_IDX);
LLVMIR_CHECK_IS(ClassByteStringCompactIndex, SPUR_CLASS_BYTESTRING_IDX);
LLVMIR_CHECK_IS(ClassLargeNegativeIntegerCompactIndex, 32);
LLVMIR_CHECK_IS(ClassLargePositiveIntegerCompactIndex, 33);
LLVMIR_CHECK_IS(pinnedBitShift(), 30);

LLVMIR_CHECK_IS(HeaderIndex, 0);
LLVMIR_CHECK_IS(LiteralStart, 1);
LLVMIR_CHECK_IS(AlternateHeaderHasPrimFlag, SPUR_METHOD_HAS_PRIM_FLAG);
LLVMIR_CHECK_IS(AlternateHeaderNumLiteralsMask, SPUR_METHOD_NUMLITS_MASK);
LLVMIR_CHECK_IS(MethodHeaderArgCountShift, SPUR_METHOD_ARG_SHIFT);
LLVMIR_CHECK_IS(MethodHeaderTempCountShift, SPUR_METHOD_TEMP_SHIFT);
LLVMIR_CHECK_IS(FullClosureOuterContextIndex, 0);
LLVMIR_CHECK_IS(FullClosureCompiledBlockIndex, 1);
LLVMIR_CHECK_IS(FullClosureNumArgsIndex, 2);
LLVMIR_CHECK_IS(FullClosureReceiverIndex, 3);
LLVMIR_CHECK_IS(FullClosureFirstCopiedValueIndex, 4);
LLVMIR_CHECK_IS(SenderIndex, 0);
LLVMIR_CHECK_IS(InstructionPointerIndex, 1);
LLVMIR_CHECK_IS(StackPointerIndex, 2);
LLVMIR_CHECK_IS(MaxQuickPrimitiveIndex, SPUR_MAX_QUICK_PRIM_INDEX);

LLVMIR_CHECK_IS(IFrameSlots, 6);
LLVMIR_CHECK_IS(FoxCallerSavedIP, SPUR_FOX_CALLER_IP);
LLVMIR_CHECK_IS(FoxSavedFP, SPUR_FOX_SAVED_FP);
LLVMIR_CHECK_IS(FoxMethod, SPUR_FOX_METHOD);
LLVMIR_CHECK_IS(FoxThisContext, SPUR_FOX_THIS_CONTEXT);
LLVMIR_CHECK_IS(FoxIFrameFlags, SPUR_FOX_IFRAME_FLAGS);
LLVMIR_CHECK_IS(FoxIFReceiver, SPUR_FOX_IF_RECEIVER);

LLVMIR_CHECK_IS(MethodCacheSelector, 1);
LLVMIR_CHECK_IS(MethodCacheClass, 2);
LLVMIR_CHECK_IS(MethodCacheMethod, 3);
LLVMIR_CHECK_IS(MethodCachePrimFunction, 4);
LLVMIR_CHECK_IS(MethodCacheEntries, LLVMIR_MC_ENTRIES);
LLVMIR_CHECK_IS(MethodCacheEntrySize, LLVMIR_MC_ENTRY_SIZE);
LLVMIR_CHECK_IS(MethodCacheMask, LLVMIR_MC_MASK);
LLVMIR_CHECK_IS(MethodCacheSize, LLVMIR_MC_SIZE);
LLVMIR_CHECK_IS(CacheProbeMax, 3);

LLVMIR_CHECK_IS(AtCacheOop, 1);
LLVMIR_CHECK_IS(AtCacheSize, 2);
LLVMIR_CHECK_IS(AtCacheFmt, 3);
LLVMIR_CHECK_IS(AtCacheFixedFields, 4);
LLVMIR_CHECK_IS(AtPutBase, LLVMIR_AC_PUT_BASE);
LLVMIR_CHECK_IS(AtCacheMask, LLVMIR_AC_MASK);
LLVMIR_CHECK_IS(AtCacheTotalSize, LLVMIR_AC_TOTAL_SIZE);

LLVMIR_CHECK_IS(COGVM, 0);
LLVMIR_CHECK_IS(BytecodeSetHasExtensions, 1);
LLVMIR_CHECK_IS(FailImbalancedPrimitives, 1);
#ifdef __EMSCRIPTEN__
#define LLVMIR_STR1(x) #x
#define LLVMIR_STR(x)  LLVMIR_STR1(x)
_Static_assert(__builtin_strcmp(LLVMIR_STR(PHARO_POLL_HEARTBEAT()), "(--ioHeartbeatPollCountdown < 0 ? ioHeartbeatPoll() : (void)0)") == 0,
    "LLVM-IR Pass 1 WebAssembly assumes sqPlatformSpecific.h PHARO_POLL_HEARTBEAT() decrements ioHeartbeatPollCountdown");
#endif

/* Verify LLVMIRHotState struct field offsets match llvm.st LLVMHotStateOffsets / LLVMPass1NativeCompiler */
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, nilObj), 0);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, trueObj), 8);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, falseObj), 16);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, methodCache), 24);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, atCache), 32);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, stackLimitPtr), 40);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, hiddenRootsObj), 48);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, specialSelectorsOop), 56);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, freeStartPtr), 64);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, scavengeThreshPtr), 72);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, argumentCountPtr), 80);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, spaceMaskToUse), 88);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, oldSpaceMask), 96);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, newSpaceMask), 104);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, newSpaceStart), 112);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, permSpaceStart), 120);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primFullClosureValue), 128);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primClass), 136);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primIdentical), 144);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primNew), 152);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primAt), 160);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primStringAt), 168);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primAtPut), 176);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primStringAtPut), 184);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, out_ip), 192);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, out_sp), 200);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, out_fp), 208);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, out_method), 216);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, out_tos), 224);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, pointHeader), 232);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primMakePoint), 240);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primSize), 248);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primNewWithArg), 256);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primIdHash), 264);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primFullClosureValueNoCS), 272);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotFastFlags), 280);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, assocClassIdx), 284);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, cleanClosureClassIdx), 288);
#ifdef LLVM_IR_JIT
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, retMap), 296);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitMethodTable), 304);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitScratch0), 312);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitScratch1), 320);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitOutEntry), 328);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, blockCounters), 336);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitBaseRsp), 344);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitBaseLr), 352);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, arrayAtClassIdx), 360);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, byteStringAtClassIdx), 364);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, byteArrayAtClassIdx), 368);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, arrayAtPutClassIdx), 372);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, byteStringAtPutClassIdx), 376);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, byteArrayAtPutClassIdx), 380);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, int32AtMatch), 292);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, int32AtPutMatch), 404);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, eqIdentClasses), 384);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, byteSymbolEqClassIdx), 392);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, byteArraySizeClassIdx), 396);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, charEqIsIdent), 400);
LLVMIR_CHECK_IS(sizeof(LLVMIRPicSlot), 32);
LLVMIR_CHECK_IS(sizeof(LLVMIRPic), 128);
LLVMIR_CHECK_IS(sizeof(LLVMIRRetMapEntry), 16);
LLVMIR_CHECK_IS(sizeof(LLVMIRJitMtblEntry), 16);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, jitMegaCache), 408);
#endif
#ifdef LLVM_IR_AOT
LLVMIR_CHECK_IS(sizeof(LLVMIRAotEntry), 48);
LLVMIR_CHECK_IS(offsetof(LLVMIRAotEntry, aot_fn), 32);
LLVMIR_CHECK_IS(offsetof(LLVMIRAotEntry, jit_e0), 40);
LLVMIR_CHECK_IS(sizeof(LLVMIRAotSlot), 64);
LLVMIR_CHECK_IS(offsetof(LLVMIRAotSlot, e), 0);
LLVMIR_CHECK_IS(offsetof(LLVMIRAotSlot, e.aot_fn), 32);
LLVMIR_CHECK_IS(offsetof(LLVMIRAotMethodKey, lit_hash), 32);
LLVMIR_CHECK_IS(offsetof(LLVMIRPicSiteProfileV4, arg0_class_idx), sizeof(LLVMIRPicSiteProfile));
_Static_assert(LLVMIR_AOT_MAX_SLOTS <= 65536U && (LLVMIR_AOT_MAX_SLOTS - 1U) <= LLVMIR_AOT_W13_IDX_MASK,
               "AOT slot cap must fit 256x256 chunk table and w[13] index mask");
#ifdef LLVM_IR_JIT
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotOutEntry), 416);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotEpochPtr), 424);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotOutPc), 432);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotArrayClassIdx), 440);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotByteArrayClassIdx), 444);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotByteStringClassIdx), 448);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotFloat32ArrayClassIdx), 456);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotFloat64ArrayClassIdx), 460);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotWordArrayClassIdx), 464);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotSelFlags), 468);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primBitXor), 472);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primAsFloat), 480);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primSmallFloatSqrt), 488);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primIntegerAt), 496);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primIntegerAtPut), 504);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotOutEpoch), 512);
#else
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotOutEntry), 296);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotEpochPtr), 304);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotOutPc), 312);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotArrayClassIdx), 320);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotByteArrayClassIdx), 324);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotByteStringClassIdx), 328);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotFloat32ArrayClassIdx), 336);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotFloat64ArrayClassIdx), 340);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotWordArrayClassIdx), 344);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotSelFlags), 348);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primBitXor), 352);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primAsFloat), 360);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primSmallFloatSqrt), 368);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primIntegerAt), 376);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, primIntegerAtPut), 384);
LLVMIR_CHECK_IS(offsetof(LLVMIRHotState, aotOutEpoch), 392);
#endif
#endif

enum {
    LLVMIR_HE_DISPATCH,
    LLVMIR_HE_SEND,
    LLVMIR_HE_EXECUTE,
    LLVMIR_HE_ACTIVATE,
    LLVMIR_HE_RETURN,
    LLVMIR_HE_CALLERRETURN,
    LLVMIR_HE_INIT
};

/* Defined in interp_pass1.o (generated from canonical.ll by LLVMPass1NativeCompiler / LLVMPass1WasmCompiler) */
extern int64_t llvmir_trampoline_run(
    LLVMIRHotState *st, char *ip, char *sp, char *fp, int64_t tos, int64_t method);

static __attribute__((noinline)) sqInt interpretGeneric(sqInt hotEntry, sqInt hotArg);

/* Unified hot-state generation counter (bumped on every invalidation, become, fast-class
 * promotion, or cache clear) so llvmir_write_out_state skips full struct syncs in O(1)! */
static uint64_t g_hot_state_gen          = 1ULL;
static uint64_t g_hot_state_synced_gen   = 0ULL;
static sqInt    g_hot_state_synced_fgc   = -1;
static const LLVMIRHotState *g_hot_state_synced_ptr = NULL;
static uint64_t g_become_epoch           = 1ULL;
static uint64_t g_point_hdr_cache        = 0ULL;
static uint64_t g_point_hdr_become_ep    = 0ULL;
static sqInt    g_point_hdr_fgc          = -1;
static Oop      g_point_hdr_cls          = 0;

/* Reflectivity-safe CleanBlockClosure classIndex cache (Pharo 14 & Pharo 15):
 * CleanBlockClosure shares FullBlockClosure's 4-slot layout (format 196612) and
 * primitiveFullClosureValue (prim 207) for #value / #value: / #value:value:, but
 * has its own Spur64 classIndex (!= 38). Verified via read-only MethodDictionary
 * lookup (rejecting NewSpace methods) and cleared on every flushMethodCache / become:. */
#define LLVMIR_CLEAN_REJ_MAX 16U
static uint32_t g_clean_closure_cand_ci = 0U;
static uint32_t g_clean_closure_ci      = 0U;
static uint32_t g_clean_closure_v2_ok   = 0U;
static uint64_t g_clean_closure_epoch   = 1ULL;
static uint64_t g_clean_closure_ver_ep  = 0ULL;
static uint32_t g_clean_mc_slot_vv      = 0xFFFFFFFFU;
static uint32_t g_clean_closure_rej[LLVMIR_CLEAN_REJ_MAX];
static uint32_t g_clean_closure_rej_cnt = 0U;

static void llvmir_mm_flush_cache(void);

static inline void
llvmir_clean_closure_invalidate(int clear_cand)
{
    g_clean_closure_epoch++;
    g_clean_closure_ci      = 0U;
    g_clean_closure_v2_ok   = 0U;
    g_clean_closure_rej_cnt = 0U;
    g_hot_state_gen++;
    if (clear_cand) {
        g_clean_closure_cand_ci = 0U;
        g_clean_mc_slot_vv      = 0xFFFFFFFFU;
        g_become_epoch++;
    }
    /* Hooked by LLVMInterpPreparer on flushMethodCache, postBecomeAction, and
     * flushMethodCacheForMethod across ALL builds (including Pass-1-only & Wasm without AOT). */
    llvmir_mm_flush_cache();
}

static void llvmir_refresh_clean_closure_ci(LLVMIRHotState *st);
static void llvmir_prim_multi_dispatch(void);
static void llvmir_prim_call_next_method(void);
static int  llvmir_mm_peek_is_generic_stub(Oop method_oop);
static void (*llvmir_mm_resolve_method_pf(Oop target_m, uint32_t *out_prim_idx))(void);
#ifdef LLVM_IR_JIT
typedef struct LLVMIRMMJitDispatchResult {
    int32_t  mode;
    int32_t  fail_code;
    Oop      target_method;
    Oop      direct_val;
    uint32_t extra_pic_flags;
    uint64_t desc_epoch;
} LLVMIRMMJitDispatchResult;
static void llvmir_mm_jit_dispatch(LLVMIRHotState *st, Oop stub_m, char *arg_sp,
                                   uint32_t nargs, int want_target_for_telemetry,
                                   LLVMIRMMJitDispatchResult *out);
#endif
#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
static int      llvmir_orc_register_generic_dispatcher(uint32_t dispatcher_id, uint64_t desc_epoch, LLVMIRGenericOrcFn fn, uint32_t unit_id);
static int      llvmir_orc_unregister_generic_dispatcher(uint32_t dispatcher_id);
static uint32_t llvmir_orc_reclaim_unit_generic_dispatchers(uint32_t unit_id);
static void     llvmir_orc_generic_dispatch_stats(uint64_t out_stats[9]);
#endif

#ifdef LLVM_IR_JIT
enum {
    LLVMIR_JIT_HINT_EAGER  = 1U << 0,
    LLVMIR_JIT_HINT_NEVER  = 1U << 1,
    LLVMIR_JIT_HINT_NO_OSR = 1U << 2
};
static uint64_t g_jit_stat_hint_never = 0;
static uint32_t llvmir_jit_method_hints(Oop m);
static uint32_t llvmir_jit_initial_threshold(Oop m);
static void     llvmir_jit_try_eager_on_send_miss(LLVMIRHotState *st, char *arg_fp);
#endif

#ifdef LLVM_IR_AOT
/* Cold calling convention for the 7 AOT-only slow-path runtime helpers on native
 * Clang x86-64 / AArch64 so caller-saved registers stay live across cold checks
 * (NEVER applied to helpers shared with Pass 1/Pass 2 stencils). */
#if defined(__clang__) && !defined(__EMSCRIPTEN__) && (defined(__x86_64__) || defined(__aarch64__))
#if defined(__ELF__)
/* On ELF shared libraries, mark preserve_most helpers protected (and link
 * libPharoVMCore.so with -Wl,-z,now) so intra-DSO AOT calls bind directly
 * without traversing glibc's lazy PLT resolver (_dl_runtime_resolve), which
 * clobbers registers (e.g. %r10 on x86-64) that preserve_most must preserve. */
#define LLVMIR_AOT_COLD_CC __attribute__((preserve_most, visibility("protected")))
#else
#define LLVMIR_AOT_COLD_CC __attribute__((preserve_most))
#endif
#define LLVMIR_AOT_COLD_HAS_PRESERVE_MOST 1U
#else
#define LLVMIR_AOT_COLD_CC
#define LLVMIR_AOT_COLD_HAS_PRESERVE_MOST 0U
#endif
#if defined(__clang__) || defined(__GNUC__)
#define LLVMIR_AOT_COLD_NOINLINE __attribute__((noinline))
#else
#define LLVMIR_AOT_COLD_NOINLINE
#endif

/* Exported from aot_pass3.o (generated by llvm.st LLVMAOTProfileCompiler via scripts/compile-aot-profile.sh) */
typedef int64_t (*LLVMIRAotFn)(LLVMIRHotState *, char *, char *, Oop, uint32_t);
extern const LLVMIRAotEntry llvmir_aot_table[];
extern const uint32_t       llvmir_aot_table_count;
extern const uint64_t       llvmir_aot_bloom[16];
extern const uint32_t       llvmir_aot_max_bclen;
#ifdef __EMSCRIPTEN__
extern void emscriptenRegisterExitHook(void (*fn)(void));
#endif
#ifdef LLVM_IR_JIT
static inline void llvmir_jit_mark_seen(Oop m);
static void        llvmir_jit_evict_speculative_caches(void);
#endif

#define LLVMIR_AOT_INIT_HTAB_SIZE 1024U

/* Exported mutable chunked AOT slot registry (256 chunks x 256 x 64B slots = 65,536 max).
 * Direct GEP/load from aot_pass3.o (Hybrid w[13] 24-bit aidx) and dynamic ORC entries. */
LLVMIRAotSlot *llvmir_aot_chunks[LLVMIR_AOT_MAX_CHUNKS] = { 0 };
#define LLVMIR_AOT_SLOT(i) \
    (&llvmir_aot_chunks[(uint32_t)(i) >> LLVMIR_AOT_CHUNK_SHIFT][(uint32_t)(i) & LLVMIR_AOT_CHUNK_MASK])

/* Optional test flag exported to ORC-compiled code for deterministic bailout stress testing. */
int32_t llvmir_aot_force_bail = 0;

/* Exported known-selector Oop cache (direct GEP/load from aot_pass3.o; zeroed on FullGC/invalidation). */
uint64_t llvmir_aot_ksel[16] = { 0 };
enum {
    LLVMIR_KSEL_BYTE_AT      = 0U,  /* "byteAt:" */
    LLVMIR_KSEL_BASIC_AT     = 1U,  /* "basicAt:" */
    LLVMIR_KSEL_BASIC_AT_PUT = 2U,  /* "basicAt:put:" */
    LLVMIR_KSEL_BYTE_AT_PUT  = 3U,  /* "byteAt:put:" */
    LLVMIR_KSEL_BIT_XOR      = 4U,  /* "bitXor:" */
    LLVMIR_KSEL_MIN          = 5U,  /* "min:" */
    LLVMIR_KSEL_MAX          = 6U,  /* "max:" */
    LLVMIR_KSEL_BETWEEN_AND  = 7U,  /* "between:and:" */
    LLVMIR_KSEL_SQRT         = 8U,  /* "sqrt" */
    LLVMIR_KSEL_SQUARED      = 9U,  /* "squared" */
    LLVMIR_KSEL_AS_FLOAT     = 10U, /* "asFloat" */
    LLVMIR_KSEL_COUNT        = 11U
};

static uint64_t g_aot_epoch = 1ULL;
static uint64_t g_orc_retire_gen = 0ULL;
static uint64_t g_orc_last_retired_hash = 0ULL;
static uint64_t g_aot_fast_flags_epoch = 0ULL;
static uint32_t g_aot_fast_flags = 0U;
static uint32_t g_aot_sel_flags  = 0U;
static uint32_t g_aot_assoc_ci = 0xFFFFFFFFU;
static uint32_t g_aot_arr_ci   = 0xFFFFFFFFU;
static uint32_t g_aot_barr_ci  = 0xFFFFFFFFU;
static uint32_t g_aot_bstr_ci  = 0xFFFFFFFFU;
static uint32_t g_aot_f32_ci   = 0xFFFFFFFFU;
static int      g_aot_f32_plugin_probed = 0;
static int      g_aot_f32_plugin_ok     = 0;
static uint32_t g_aot_f64_ci   = 0xFFFFFFFFU;
static uint32_t g_aot_word_ci  = 0xFFFFFFFFU;
#define LLVMIR_WORD_REJ_MAX 16U
static uint32_t g_aot_word_rej[LLVMIR_WORD_REJ_MAX];
static uint32_t g_aot_word_rej_cnt = 0U;
static Oop      g_aot_bitxor_sel   = 0;
static sqInt    g_aot_bitxor_fgc   = -1;
static uint32_t g_aot_dict_ci = 0U;
static uint32_t g_aot_assoc_kv_mask = 0U;
static uint32_t g_aot_arr_ops_mask = 0U;
static uint32_t g_aot_mc_slot_vv   = 0xFFFFFFFFU;
static uint32_t g_aot_mc_slot_ado  = 0xFFFFFFFFU;
static uint32_t g_aot_mc_slot_akey = 0xFFFFFFFFU;
static uint32_t g_aot_mc_slot_ispt = 0xFFFFFFFFU;
static uint64_t g_aot_seen_bloom[1024] __attribute__((aligned(64)));
static sqInt    g_aot_bloom_scav = -1;
static sqInt    g_aot_bloom_fgc  = -1;
static usqInt   g_aot_eden_watermark      = 0U;
static sqInt    g_aot_eden_watermark_scav = -1;
static sqInt    g_aot_eden_watermark_fgc  = -1;

static inline void
llvmir_aot_observe_eden(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    g_aot_eden_watermark      = (usqInt)GIV(freeStart);
    g_aot_eden_watermark_scav = GIV(statScavenges);
    g_aot_eden_watermark_fgc  = GIV(statFullGCs);
}

static inline void
llvmir_aot_observe_eden_if_in_eden(Oop m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!OOP_IS_PTR(m)) return;
    usqInt mu = (usqInt)m;
    if (mu >= (usqInt)GIV(eden).start && mu < (usqInt)GIV(freeStart)) {
        g_aot_eden_watermark      = (usqInt)GIV(freeStart);
        g_aot_eden_watermark_scav = GIV(statScavenges);
        g_aot_eden_watermark_fgc  = GIV(statFullGCs);
    }
}

static inline int
llvmir_aot_is_unobserved_eden(Oop m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!OOP_IS_PTR(m)) return 0;
    usqInt mu = (usqInt)m;
    if (mu < (usqInt)GIV(eden).start || mu >= (usqInt)GIV(freeStart)) {
        return 0;
    }
    return g_aot_eden_watermark == 0U
        || GIV(statScavenges) != g_aot_eden_watermark_scav
        || GIV(statFullGCs) != g_aot_eden_watermark_fgc
        || mu >= g_aot_eden_watermark;
}

static inline void
llvmir_aot_mark_seen(Oop m)
{
    uint64_t k = (uint64_t)m >> 4;
    uint32_t b1 = (uint32_t)(k & 65535ULL);
    uint32_t b2 = (uint32_t)(((k * 2654435761ULL) >> 16) & 65535ULL);
    g_aot_seen_bloom[b1 >> 6] |= (1ULL << (b1 & 63U));
    g_aot_seen_bloom[b2 >> 6] |= (1ULL << (b2 & 63U));
}

static inline int
llvmir_aot_maybe_seen(Oop m)
{
    uint64_t k = (uint64_t)m >> 4;
    uint32_t b1 = (uint32_t)(k & 65535ULL);
    uint32_t b2 = (uint32_t)(((k * 2654435761ULL) >> 16) & 65535ULL);
    return (((g_aot_seen_bloom[b1 >> 6] >> (b1 & 63U))
             & (g_aot_seen_bloom[b2 >> 6] >> (b2 & 63U))) & 1ULL) != 0;
}

static inline void
llvmir_aot_sync_bloom_gc(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (__builtin_expect(GIV(statScavenges) == g_aot_bloom_scav
                         && GIV(statFullGCs) == g_aot_bloom_fgc, 1)) {
        return;
    }
    /* After any GC that may have relocated a CompiledMethod, re-mark every live
     * methodCache method (plus clear stale bits) so the Bloom filter stays 100% sound! */
    memset(g_aot_seen_bloom, 0, sizeof(g_aot_seen_bloom));
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheSelector] != 0) {
            llvmir_aot_mark_seen((Oop)GIV(methodCache)[i + MethodCacheMethod]);
        }
    }
    g_aot_bloom_scav = GIV(statScavenges);
    g_aot_bloom_fgc  = GIV(statFullGCs);
}
static int32_t *g_aot_htab      = NULL;
static uint32_t g_aot_htab_size = 0U;
static uint32_t g_aot_htab_mask = 0U;
static uint32_t g_aot_live      = 0U;
static uint32_t g_aot_tomb      = 0U;
static uint32_t g_aot_count     = 0U;
static uint32_t g_aot_static_count  = 0U;
static uint32_t g_aot_live_count    = 0U;
static uint32_t g_aot_retired_count = 0U;
static uint32_t g_aot_max_bclen = 0U;
static uint64_t g_aot_bloom[64] __attribute__((aligned(64)));
static int32_t *g_aot_shadowed_chunks[LLVMIR_AOT_MAX_CHUNKS] = { 0 };
typedef struct LLVMIRAotSlotMeta {
    uint64_t lit_hash;
    uint64_t compiled_epoch;
} LLVMIRAotSlotMeta;
static LLVMIRAotSlotMeta *g_aot_meta_chunks[LLVMIR_AOT_MAX_CHUNKS] = { 0 };
#define LLVMIR_AOT_META(i) \
    (&g_aot_meta_chunks[(uint32_t)(i) >> LLVMIR_AOT_CHUNK_SHIFT][(uint32_t)(i) & LLVMIR_AOT_CHUNK_MASK])
static uint64_t g_aot_spec_max_epoch = 0ULL;
static uint32_t g_aot_lit_keyed_count = 0U;
static uint64_t g_aot_lit_keyed_max_become_epoch = 0ULL;
static int32_t *g_aot_free_slots = NULL;
static uint32_t g_aot_free_count = 0U;
static uint32_t g_aot_free_cap   = 0U;
static uint8_t  g_aot_htab_ready = 0;
static uint8_t  g_aot_stats_registered = 0;
static uint8_t  g_aot_stats_printed = 0;
static uint64_t g_aot_stat_matches = 0;
static uint64_t g_aot_stat_first_calls = 0;
static uint64_t g_aot_stat_osr_entries = 0;
static uint64_t g_aot_stat_prim_stays = 0;
static uint64_t g_aot_stat_prim_bails = 0;
static uint64_t g_aot_stat_prim_bail_sw = 0;
static uint64_t g_aot_stat_prim_bail_fail = 0;
static uint64_t g_aot_stat_prim_bail_ep = 0;
static uint64_t g_aot_stat_prim_bail_ip = 0;
static uint64_t g_aot_stat_miss_stays = 0;
static uint64_t g_aot_stat_miss_bails = 0;
static uint64_t g_aot_stat_invals = 0;

/* Safe bailout stub installed in retired AOT slots: writes exact Pass 1 State 0
 * resumption state into st->out_* and returns AOT_BAILOUT_SENTINEL (7). */
int64_t
llvmir_aot_retired_stub(LLVMIRHotState *st, char *arg_sp, char *arg_fp, Oop arg_method, uint32_t dpc)
{
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)arg_method + 8U);
    uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    uint32_t pc_off = (dpc >> 8);
    if (pc_off > 0U) pc_off -= 1U;
    st->out_ip     = (char *)(uintptr_t)arg_method + bcs + pc_off;
    st->out_sp     = arg_sp;
    st->out_fp     = arg_fp;
    st->out_method = arg_method;
    st->out_tos    = 0;
#ifdef LLVM_IR_JIT
    st->jitOutEntry = NULL;
#endif
    st->aotOutEntry = NULL;
    st->aotOutPc    = 0U;
    st->aotOutEpoch = 0ULL;
    return 7;
}

static inline void
llvmir_aot_bloom_bits(uint64_t hd, uint32_t bc_len, uint8_t bc0, uint32_t *b1_out, uint32_t *b2_out)
{
    uint64_t bk = hd ^ ((uint64_t)bc_len << 32) ^ ((uint64_t)bc0 << 48);
    *b1_out = (uint32_t)((bk * 0x9E3779B97F4A7C15ULL) >> 52);
    *b2_out = (uint32_t)(((bk ^ (bk >> 29)) * 0xBF58476D1CE4E5B9ULL) >> 52);
}

static inline void
llvmir_aot_bloom_add(uint64_t hd, uint32_t bc_len, uint8_t bc0)
{
    uint32_t b1, b2;
    llvmir_aot_bloom_bits(hd, bc_len, bc0, &b1, &b2);
    g_aot_bloom[b1 >> 6] |= (1ULL << (b1 & 63U));
    g_aot_bloom[b2 >> 6] |= (1ULL << (b2 & 63U));
}

static inline int
llvmir_aot_bloom_test(uint64_t hd, uint32_t bc_len, uint8_t bc0)
{
    uint32_t b1, b2;
    llvmir_aot_bloom_bits(hd, bc_len, bc0, &b1, &b2);
    return ((((g_aot_bloom[b1 >> 6] >> (b1 & 63U))
              & (g_aot_bloom[b2 >> 6] >> (b2 & 63U))) & 1ULL) != 0ULL);
}

static void
llvmir_aot_bloom_rebuild(void)
{
    memset(g_aot_bloom, 0, sizeof(g_aot_bloom));
    if (!g_aot_htab) return;
    for (uint32_t i = 0; i < g_aot_htab_size; i++) {
        int32_t idx = g_aot_htab[i];
        if (idx >= 0) {
            const LLVMIRAotSlot *s = LLVMIR_AOT_SLOT((uint32_t)idx);
            if ((s->state == LLVMIR_AOT_SLOT_STATIC || s->state == LLVMIR_AOT_SLOT_LIVE)
                && s->e.bc_bytes != NULL && s->e.bc_len > 0U) {
                llvmir_aot_bloom_add(s->e.header_oop, s->e.bc_len, s->e.bc_bytes[0]);
            }
        }
    }
}

static inline int32_t
llvmir_aot_get_shadowed_static(int32_t slot_idx)
{
    if (slot_idx < 0 || (uint32_t)slot_idx >= LLVMIR_AOT_MAX_SLOTS) return -1;
    uint32_t u = (uint32_t)slot_idx;
    int32_t *chunk = g_aot_shadowed_chunks[u >> LLVMIR_AOT_CHUNK_SHIFT];
    return chunk ? chunk[u & LLVMIR_AOT_CHUNK_MASK] : -1;
}

static inline void
llvmir_aot_set_shadowed_static(int32_t slot_idx, int32_t static_idx)
{
    if (slot_idx < 0 || (uint32_t)slot_idx >= LLVMIR_AOT_MAX_SLOTS) return;
    uint32_t u = (uint32_t)slot_idx;
    int32_t *chunk = g_aot_shadowed_chunks[u >> LLVMIR_AOT_CHUNK_SHIFT];
    if (chunk) {
        chunk[u & LLVMIR_AOT_CHUNK_MASK] = static_idx;
    }
}

static LLVMIRAotSlot *
llvmir_aot_alloc_slot(int32_t *slot_idx_out, int32_t *err_out)
{
    if (err_out) *err_out = 0;
    if (g_aot_free_count > 0U) {
        uint32_t idx = (uint32_t)g_aot_free_slots[--g_aot_free_count];
        llvmir_aot_set_shadowed_static((int32_t)idx, -1);
        LLVMIR_AOT_META(idx)->lit_hash       = 0ULL;
        LLVMIR_AOT_META(idx)->compiled_epoch = 0ULL;
        *slot_idx_out = (int32_t)idx;
        return LLVMIR_AOT_SLOT(idx);
    }
    if (g_aot_count >= LLVMIR_AOT_MAX_SLOTS) {
        if (err_out) *err_out = LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
        return NULL;
    }
    uint32_t idx = g_aot_count;
    uint32_t ci = idx >> LLVMIR_AOT_CHUNK_SHIFT;
    if (!llvmir_aot_chunks[ci]) {
        LLVMIRAotSlot *chunk = (LLVMIRAotSlot *)calloc(LLVMIR_AOT_CHUNK_SIZE, sizeof(LLVMIRAotSlot));
        if (!chunk) {
            if (err_out) *err_out = LLVMIR_ORC_ERR_OOM;
            return NULL;
        }
        int32_t *schunk = (int32_t *)malloc(LLVMIR_AOT_CHUNK_SIZE * sizeof(int32_t));
        if (!schunk) {
            free(chunk);
            if (err_out) *err_out = LLVMIR_ORC_ERR_OOM;
            return NULL;
        }
        LLVMIRAotSlotMeta *mchunk = (LLVMIRAotSlotMeta *)calloc(LLVMIR_AOT_CHUNK_SIZE, sizeof(LLVMIRAotSlotMeta));
        if (!mchunk) {
            free(schunk);
            free(chunk);
            if (err_out) *err_out = LLVMIR_ORC_ERR_OOM;
            return NULL;
        }
        for (uint32_t j = 0; j < LLVMIR_AOT_CHUNK_SIZE; j++) {
            schunk[j] = -1;
        }
        llvmir_aot_chunks[ci]     = chunk;
        g_aot_shadowed_chunks[ci] = schunk;
        g_aot_meta_chunks[ci]     = mchunk;
    }
    g_aot_count = idx + 1U;
    *slot_idx_out = (int32_t)idx;
    return LLVMIR_AOT_SLOT(idx);
}

static void
llvmir_aot_htab_insert_raw(int32_t *htab, uint32_t mask, uint32_t size, int32_t slot_idx)
{
    uint64_t h = LLVMIR_AOT_SLOT((uint32_t)slot_idx)->e.hash;
    uint32_t start = (uint32_t)(h & mask);
    for (uint32_t step = 0; step < size; step++) {
        uint32_t pos = (start + step) & mask;
        if (htab[pos] < 0) {
            if (htab[pos] == -2 && htab == g_aot_htab && g_aot_tomb > 0U) {
                g_aot_tomb--;
            }
            htab[pos] = slot_idx;
            return;
        }
    }
}

static int
llvmir_aot_htab_rehash(uint32_t new_size)
{
    int32_t *ntab = (int32_t *)malloc((size_t)new_size * sizeof(int32_t));
    if (!ntab) return 0;
    for (uint32_t i = 0; i < new_size; i++) {
        ntab[i] = -1;
    }
    uint32_t nmask = new_size - 1U;
    uint32_t nlive = 0U;
    if (g_aot_htab) {
        for (uint32_t i = 0; i < g_aot_htab_size; i++) {
            int32_t idx = g_aot_htab[i];
            if (idx >= 0) {
                const LLVMIRAotSlot *s = LLVMIR_AOT_SLOT((uint32_t)idx);
                if (s->state == LLVMIR_AOT_SLOT_STATIC || s->state == LLVMIR_AOT_SLOT_LIVE) {
                    llvmir_aot_htab_insert_raw(ntab, nmask, new_size, idx);
                    nlive++;
                }
            }
        }
        free(g_aot_htab);
    }
    g_aot_htab      = ntab;
    g_aot_htab_size = new_size;
    g_aot_htab_mask = nmask;
    g_aot_live      = nlive;
    g_aot_tomb      = 0U;
    llvmir_aot_bloom_rebuild();
    return 1;
}

static int32_t
llvmir_aot_htab_find_pos(uint64_t h, uint64_t hd, uint32_t bc_len, const uint8_t *bc)
{
    if (!g_aot_htab || g_aot_htab_size == 0U) return -1;
    uint32_t start = (uint32_t)(h & g_aot_htab_mask);
    for (uint32_t step = 0; step < g_aot_htab_size; step++) {
        uint32_t pos = (start + step) & g_aot_htab_mask;
        int32_t idx = g_aot_htab[pos];
        if (idx == -1) return -1;
        if (idx == -2) continue;
        const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)idx);
        if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
            && (as->e.flags & (LLVMIR_AOT_FLAG_SPECULATIVE | LLVMIR_AOT_FLAG_LIT_KEYED)) == 0U
            && as->e.hash == h && as->e.header_oop == hd && as->e.bc_len == bc_len
            && as->e.bc_bytes != NULL && memcmp(bc, as->e.bc_bytes, bc_len) == 0) {
            return (int32_t)pos;
        }
    }
    return -1;
}

static int32_t
llvmir_aot_htab_find_pos_spec(uint64_t h, uint64_t hd, uint32_t bc_len,
                              const uint8_t *bc, uint64_t lit_hash)
{
    if (!g_aot_htab || g_aot_htab_size == 0U) return -1;
    uint32_t start = (uint32_t)(h & g_aot_htab_mask);
    for (uint32_t step = 0; step < g_aot_htab_size; step++) {
        uint32_t pos = (start + step) & g_aot_htab_mask;
        int32_t idx = g_aot_htab[pos];
        if (idx == -1) return -1;
        if (idx == -2) continue;
        const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)idx);
        if (as->state == LLVMIR_AOT_SLOT_LIVE
            && (as->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) != 0U
            && as->e.hash == h && as->e.header_oop == hd && as->e.bc_len == bc_len
            && LLVMIR_AOT_META((uint32_t)idx)->lit_hash == lit_hash
            && as->e.bc_bytes != NULL && memcmp(bc, as->e.bc_bytes, bc_len) == 0) {
            return (int32_t)pos;
        }
    }
    return -1;
}

static int32_t
llvmir_aot_htab_find_pos_lit(uint64_t h, uint64_t hd, uint32_t bc_len,
                             const uint8_t *bc, uint64_t lit_hash)
{
    if (!g_aot_htab || g_aot_htab_size == 0U) return -1;
    uint32_t start = (uint32_t)(h & g_aot_htab_mask);
    for (uint32_t step = 0; step < g_aot_htab_size; step++) {
        uint32_t pos = (start + step) & g_aot_htab_mask;
        int32_t idx = g_aot_htab[pos];
        if (idx == -1) return -1;
        if (idx == -2) continue;
        const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)idx);
        if (as->state == LLVMIR_AOT_SLOT_LIVE
            && (as->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) == 0U
            && (as->e.flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U
            && as->e.hash == h && as->e.header_oop == hd && as->e.bc_len == bc_len
            && LLVMIR_AOT_META((uint32_t)idx)->lit_hash == lit_hash
            && as->e.bc_bytes != NULL && memcmp(bc, as->e.bc_bytes, bc_len) == 0) {
            return (int32_t)pos;
        }
    }
    return -1;
}

static int
llvmir_aot_htab_remove_slot(int32_t target_slot)
{
    if (!g_aot_htab || g_aot_htab_size == 0U || target_slot < 0) return 0;
    uint64_t h = LLVMIR_AOT_SLOT((uint32_t)target_slot)->e.hash;
    uint32_t start = (uint32_t)(h & g_aot_htab_mask);
    for (uint32_t step = 0; step < g_aot_htab_size; step++) {
        uint32_t pos = (start + step) & g_aot_htab_mask;
        int32_t idx = g_aot_htab[pos];
        if (idx == -1) return 0;
        if (idx == target_slot) {
            g_aot_htab[pos] = -2;
            if (g_aot_live > 0U) g_aot_live--;
            g_aot_tomb++;
            return 1;
        }
    }
    return 0;
}

static void
llvmir_aot_print_stats(void)
{
    if (g_aot_stats_printed) return;
    g_aot_stats_printed = 1;
    fprintf(stderr,
        "[LLVM-IR Pass 3 AOT] table=%u matches=%llu first_calls=%llu osr=%llu "
        "prim_stay=%llu prim_bail=%llu(sw=%llu fail=%llu ep=%llu ip=%llu) "
        "miss_stay=%llu miss_bail=%llu invals=%llu fast_flags=0x%x sel_flags=0x%x clean_ci=%u "
        "static=%u live=%u retired=%u\n",
        (unsigned int)g_aot_count,
        (unsigned long long)g_aot_stat_matches,
        (unsigned long long)g_aot_stat_first_calls,
        (unsigned long long)g_aot_stat_osr_entries,
        (unsigned long long)g_aot_stat_prim_stays,
        (unsigned long long)g_aot_stat_prim_bails,
        (unsigned long long)g_aot_stat_prim_bail_sw,
        (unsigned long long)g_aot_stat_prim_bail_fail,
        (unsigned long long)g_aot_stat_prim_bail_ep,
        (unsigned long long)g_aot_stat_prim_bail_ip,
        (unsigned long long)g_aot_stat_miss_stays,
        (unsigned long long)g_aot_stat_miss_bails,
        (unsigned long long)g_aot_stat_invals,
        (unsigned int)g_aot_fast_flags,
        (unsigned int)g_aot_sel_flags,
        (unsigned int)g_clean_closure_ci,
        (unsigned int)g_aot_static_count,
        (unsigned int)g_aot_live_count,
        (unsigned int)g_aot_retired_count);
    fflush(stderr);
}

static void
llvmir_aot_init_htab(void)
{
    if (g_aot_htab_ready) return;
    uint32_t n = llvmir_aot_table_count;
    if (n > LLVMIR_AOT_MAX_SLOTS) {
        n = LLVMIR_AOT_MAX_SLOTS;
    }
    uint32_t init_size = LLVMIR_AOT_INIT_HTAB_SIZE;
    while ((n + 1U) * 2U >= init_size && init_size < (LLVMIR_AOT_MAX_SLOTS * 4U)) {
        init_size *= 2U;
    }
    int32_t *htab = (int32_t *)malloc((size_t)init_size * sizeof(int32_t));
    if (!htab) {
        g_aot_htab      = NULL;
        g_aot_htab_size = 0U;
        g_aot_htab_mask = 0U;
        return;
    }
    g_aot_htab       = htab;
    g_aot_htab_size  = init_size;
    g_aot_htab_mask  = init_size - 1U;
    g_aot_htab_ready = 1;
    for (uint32_t i = 0; i < init_size; i++) {
        g_aot_htab[i] = -1;
    }
    memset(g_aot_bloom, 0, sizeof(g_aot_bloom));
    g_aot_max_bclen = llvmir_aot_max_bclen;
    for (uint32_t i = 0; i < n; i++) {
        int32_t slot_idx = -1;
        int32_t alloc_err = 0;
        LLVMIRAotSlot *slot = llvmir_aot_alloc_slot(&slot_idx, &alloc_err);
        if (!slot) break;
        slot->e     = llvmir_aot_table[i];
        slot->state = LLVMIR_AOT_SLOT_STATIC;
        slot->unit  = 0U;
        slot->hits  = 0ULL;
        llvmir_aot_htab_insert_raw(g_aot_htab, g_aot_htab_mask, g_aot_htab_size, slot_idx);
        g_aot_live++;
        g_aot_static_count++;
        if (slot->e.bc_bytes != NULL && slot->e.bc_len > 0U) {
            llvmir_aot_bloom_add(slot->e.header_oop, slot->e.bc_len, slot->e.bc_bytes[0]);
            if (slot->e.bc_len > g_aot_max_bclen) {
                g_aot_max_bclen = slot->e.bc_len;
            }
        }
    }
    if (!g_aot_stats_registered) {
        g_aot_stats_registered = 1;
        const char *env = getenv("LLVMIR_AOT_STATS");
        if (env && env[0] == '1') {
#ifdef __EMSCRIPTEN__
            emscriptenRegisterExitHook(llvmir_aot_print_stats);
#else
            atexit(llvmir_aot_print_stats);
#endif
        }
    }
}

static inline uint64_t
llvmir_aot_fnv1a_64(uint64_t hd, uint32_t bc_len, const uint8_t *bc)
{
    uint64_t h = 14695981039346656037ULL;
    const uint64_t prime = 1099511628211ULL;
    for (int i = 0; i < 8; i++) {
        h ^= (uint64_t)((hd >> (i * 8)) & 0xFFULL);
        h *= prime;
    }
    for (int i = 0; i < 4; i++) {
        h ^= (uint64_t)((bc_len >> (i * 8)) & 0xFFU);
        h *= prime;
    }
    for (uint32_t i = 0; i < bc_len; i++) {
        h ^= (uint64_t)bc[i];
        h *= prime;
    }
    return h;
}

static inline int
llvmir_aot_extract_method_meta(uintptr_t method_oop, uint64_t *hd_out,
                               uint32_t *bc_len_out, const uint8_t **bc_out)
{
    Oop m = (Oop)method_oop;
    if (!m || !OOP_IS_PTR(m)) return 0;
    uint32_t hdr0 = *(uint32_t *)(uintptr_t)m;
    uint32_t fmt = (hdr0 >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_METHOD) return 0;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8);
    /* Must be SistaV1 (signFlag=1) and pure Smalltalk (hasPrimitive=0) */
    if ((hd >> 63) == 0ULL || (hd & SPUR_METHOD_HAS_PRIM_FLAG) != 0ULL) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t mbytes = 8ULL + ns * 8ULL - (uint64_t)(fmt & 7U);
    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    /* Pharo CompiledMethod has a 5-byte trailer */
    if (mbytes <= (uint64_t)bc_start + 5ULL) return 0;
    uint32_t bc_len = (uint32_t)(mbytes - (uint64_t)bc_start - 5ULL);
    if (bc_len == 0U || bc_len > LLVMIR_AOT_MAX_BCLEN_CAP) return 0;
    *hd_out     = hd;
    *bc_len_out = bc_len;
    *bc_out     = (const uint8_t *)(uintptr_t)m + bc_start;
    return 1;
}

static inline void
llvmir_fnv_u8(uint64_t *h, uint8_t b)
{
    *h ^= (uint64_t)b;
    *h *= 1099511628211ULL;
}

static inline void
llvmir_fnv_u32_le(uint64_t *h, uint32_t v)
{
    llvmir_fnv_u8(h, (uint8_t)(v & 0xFFU));
    llvmir_fnv_u8(h, (uint8_t)((v >> 8) & 0xFFU));
    llvmir_fnv_u8(h, (uint8_t)((v >> 16) & 0xFFU));
    llvmir_fnv_u8(h, (uint8_t)((v >> 24) & 0xFFU));
}

static inline void
llvmir_fnv_u64_le(uint64_t *h, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        llvmir_fnv_u8(h, (uint8_t)((v >> (i * 8)) & 0xFFULL));
    }
}

static inline void
llvmir_fnv_bytes(uint64_t *h, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0U; i < n; i++) {
        llvmir_fnv_u8(h, p[i]);
    }
}

static inline Oop
llvmir_aot_follow_fwd(Oop o)
{
    for (int hop = 0; hop < 8 && o != 0 && OOP_IS_PTR(o); hop++) {
        uint32_t ci = (*(uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
        if (ci != SPUR_FWD_PUN) break;
        o = *(Oop *)((char *)(uintptr_t)o + 8U);
    }
    return o;
}

/* 100% GC-invariant FNV-1a 64-bit hash over a Spur64 CompiledMethod's literal frame.
 * Must match Smalltalk Lane B bit-for-bit; returns 0 only for non-method/invalid oops,
 * and maps valid hash 0 to 1 so 0 safely means "no lit_hash". */
static uint64_t
llvmir_aot_compute_lit_hash(Oop method_oop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    method_oop = llvmir_aot_follow_fwd(method_oop);
    if (method_oop == 0 || !OOP_IS_PTR(method_oop)) return 0ULL;
    uint32_t mhdr0 = *(uint32_t *)(uintptr_t)method_oop;
    uint32_t mci = mhdr0 & SPUR_CLASS_INDEX_MASK;
    if (mci == 0U || mci == SPUR_FWD_PUN) return 0ULL;
    uint32_t mfmt = (mhdr0 >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (mfmt < SPUR_FMT_FIRST_METHOD) return 0ULL;

    uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)method_oop + 7U);
    if (mns == 255ULL) {
        mns = (*(uint64_t *)((char *)(uintptr_t)method_oop - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t header_oop = *(uint64_t *)((char *)(uintptr_t)method_oop + 8U);
    uint32_t numLiterals = (uint32_t)((header_oop >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if ((uint64_t)numLiterals + 1ULL > mns) {
        return 0ULL;
    }

    uint64_t h = 14695981039346656037ULL;
    llvmir_fnv_u32_le(&h, numLiterals);
    Oop nil_v = (Oop)GIV(nilObj);

    for (uint32_t i = 0U; i < numLiterals; i++) {
        Oop lit = *(Oop *)((char *)(uintptr_t)method_oop + 16U + (size_t)i * 8U);
        lit = llvmir_aot_follow_fwd(lit);

        /* Case 1 — Immediate (SmallInteger / Character / SmallFloat64) */
        if (!OOP_IS_PTR(lit)) {
            llvmir_fnv_u8(&h, 0x01U);
            llvmir_fnv_u64_le(&h, (uint64_t)lit);
            continue;
        }
        if (lit == 0) {
            llvmir_fnv_u8(&h, 0x05U);
            llvmir_fnv_u32_le(&h, 0U);
            llvmir_fnv_u32_le(&h, 0U);
            continue;
        }

        uint64_t oh = *(uint64_t *)(uintptr_t)lit;
        uint32_t fmt = (uint32_t)((oh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
        uint64_t rawSlots = oh >> SPUR_NUM_SLOTS_SHIFT;
        if (rawSlots == 255ULL) {
            rawSlots = (*(uint64_t *)((char *)(uintptr_t)lit - 8U)) & 0x00FFFFFFFFFFFFFFULL;
        }

        /* Case 2 — Byte object (ByteSymbol, ByteString, ByteArray) */
        if (fmt >= 16U && fmt <= 23U) {
            uint64_t rawBytes = (rawSlots == 0ULL) ? 0ULL : (rawSlots * 8ULL - (uint64_t)(fmt & 7U));
            uint32_t byteLen = (rawBytes > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)rawBytes;
            llvmir_fnv_u8(&h, 0x02U);
            llvmir_fnv_u32_le(&h, byteLen);
            llvmir_fnv_bytes(&h, (const uint8_t *)((char *)(uintptr_t)lit + 8U),
                             byteLen <= 65536U ? byteLen : 65536U);
            continue;
        }

        /* Case 2b — 32-bit word object (WideSymbol, WideString, WordArray, Float32Array, etc.) */
        if (fmt == 10U || fmt == 11U) {
            uint64_t rawWords = (rawSlots == 0ULL) ? 0ULL : (rawSlots * 2ULL - (uint64_t)(fmt & 1U));
            uint32_t wordLen = (rawWords > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)rawWords;
            uint32_t wordsToHash = wordLen <= 16384U ? wordLen : 16384U;
            const uint32_t *words = (const uint32_t *)((char *)(uintptr_t)lit + 8U);
            llvmir_fnv_u8(&h, 0x06U);
            llvmir_fnv_u32_le(&h, wordLen);
            for (uint32_t w = 0U; w < wordsToHash; w++) {
                llvmir_fnv_u32_le(&h, words[w]);
            }
            continue;
        }

        /* Case 3 — Last literal (methodClass association: slot 1 = Class/Metaclass) */
        if (i == numLiterals - 1U && fmt <= 5U && rawSlots >= 2ULL) {
            Oop val = *(Oop *)((char *)(uintptr_t)lit + 16U);
            val = llvmir_aot_follow_fwd(val);
            if (val != 0 && OOP_IS_PTR(val) && val != nil_v) {
                uint32_t clsHash = (*(uint32_t *)((char *)(uintptr_t)val + 4U)) & SPUR_CLASS_INDEX_MASK;
                llvmir_fnv_u8(&h, 0x04U);
                llvmir_fnv_u32_le(&h, clsHash);
                continue;
            }
        }

        /* Case 4 — Penultimate literal (AdditionalMethodState: slot 1 = selector ByteSymbol/WideSymbol) */
        if (numLiterals >= 2U && i == numLiterals - 2U && fmt <= 5U && rawSlots >= 2ULL) {
            Oop sel = *(Oop *)((char *)(uintptr_t)lit + 16U);
            sel = llvmir_aot_follow_fwd(sel);
            if (sel != 0 && OOP_IS_PTR(sel)) {
                uint64_t soh = *(uint64_t *)(uintptr_t)sel;
                uint32_t sfmt = (uint32_t)((soh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
                if (sfmt >= 16U && sfmt <= 23U) {
                    uint64_t sRawSlots = soh >> SPUR_NUM_SLOTS_SHIFT;
                    if (sRawSlots == 255ULL) {
                        sRawSlots = (*(uint64_t *)((char *)(uintptr_t)sel - 8U)) & 0x00FFFFFFFFFFFFFFULL;
                    }
                    uint64_t sRawBytes = (sRawSlots == 0ULL) ? 0ULL : (sRawSlots * 8ULL - (uint64_t)(sfmt & 7U));
                    uint32_t selByteLen = (sRawBytes > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)sRawBytes;
                    llvmir_fnv_u8(&h, 0x03U);
                    llvmir_fnv_u32_le(&h, selByteLen);
                    llvmir_fnv_bytes(&h, (const uint8_t *)((char *)(uintptr_t)sel + 8U),
                                     selByteLen <= 65536U ? selByteLen : 65536U);
                    continue;
                } else if (sfmt == 10U || sfmt == 11U) {
                    uint64_t sRawSlots = soh >> SPUR_NUM_SLOTS_SHIFT;
                    if (sRawSlots == 255ULL) {
                        sRawSlots = (*(uint64_t *)((char *)(uintptr_t)sel - 8U)) & 0x00FFFFFFFFFFFFFFULL;
                    }
                    uint64_t sRawWords = (sRawSlots == 0ULL) ? 0ULL : (sRawSlots * 2ULL - (uint64_t)(sfmt & 1U));
                    uint32_t selWordLen = (sRawWords > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)sRawWords;
                    uint32_t selWordsToHash = selWordLen <= 16384U ? selWordLen : 16384U;
                    const uint32_t *selWords = (const uint32_t *)((char *)(uintptr_t)sel + 8U);
                    llvmir_fnv_u8(&h, 0x07U);
                    llvmir_fnv_u32_le(&h, selWordLen);
                    for (uint32_t w = 0U; w < selWordsToHash; w++) {
                        llvmir_fnv_u32_le(&h, selWords[w]);
                    }
                    continue;
                }
            }
        }

        /* Case 5 — Any other pointer literal */
        uint32_t ci = (uint32_t)(oh & SPUR_CLASS_INDEX_MASK);
        uint32_t numSlots = (rawSlots > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)rawSlots;
        llvmir_fnv_u8(&h, 0x05U);
        llvmir_fnv_u32_le(&h, ci);
        llvmir_fnv_u32_le(&h, numSlots);
    }

    return (h == 0ULL) ? 1ULL : h;
}

static int
llvmir_aot_compute_key_impl(uintptr_t method_oop, LLVMIRAotMethodKey *out)
{
    if (!out) return 0;
    uint64_t hd = 0ULL;
    uint32_t bc_len = 0U;
    const uint8_t *bc = NULL;
    if (!llvmir_aot_extract_method_meta(method_oop, &hd, &bc_len, &bc)) {
        return 0;
    }
    llvmir_aot_observe_eden_if_in_eden((Oop)method_oop);
    out->header_oop = hd;
    out->bc_len     = bc_len;
    out->bc_bytes   = bc;
    out->hash       = llvmir_aot_fnv1a_64(hd, bc_len, bc);
    out->lit_hash   = llvmir_aot_compute_lit_hash((Oop)method_oop);
    return 1;
}

static inline int
llvmir_aot_compute_any_method_key(uintptr_t method_oop, uint64_t *hd_out,
                                  uint64_t *hash_out, uint32_t *bc_len_out,
                                  uint64_t *lit_hash_out)
{
    Oop m = (Oop)method_oop;
    if (!m || !OOP_IS_PTR(m)) return 0;
    uint32_t hdr0 = *(uint32_t *)(uintptr_t)m;
    uint32_t ci = hdr0 & SPUR_CLASS_INDEX_MASK;
    if (ci == 0U || ci == SPUR_FWD_PUN) return 0;
    uint32_t fmt = (hdr0 >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_METHOD) return 0;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8);
    if ((hd >> 63) == 0ULL) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t mbytes = 8ULL + ns * 8ULL - (uint64_t)(fmt & 7U);
    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    if (mbytes <= (uint64_t)bc_start + 5ULL) return 0;
    uint32_t bc_len = (uint32_t)(mbytes - (uint64_t)bc_start - 5ULL);
    if (bc_len == 0U || bc_len > LLVMIR_AOT_MAX_BCLEN_CAP) return 0;
    const uint8_t *bc = (const uint8_t *)(uintptr_t)m + bc_start;
    *hd_out     = hd;
    *bc_len_out = bc_len;
    *hash_out   = llvmir_aot_fnv1a_64(hd, bc_len, bc);
    if (lit_hash_out) {
        *lit_hash_out = llvmir_aot_compute_lit_hash(m);
    }
    return 1;
}

static int
llvmir_aot_has_key(uint64_t header_oop, uint64_t hash, uint32_t bc_len, uint64_t lit_hash)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!g_aot_htab || g_aot_htab_size == 0U || g_aot_live == 0U) return 0;
    uint32_t start = (uint32_t)(hash & g_aot_htab_mask);
    for (uint32_t step = 0U; step < g_aot_htab_size; step++) {
        uint32_t pos = (start + step) & g_aot_htab_mask;
        int32_t idx = g_aot_htab[pos];
        if (idx == -1) return 0;
        if (idx == -2) continue;
        const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)idx);
        if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
            && as->e.hash == hash && as->e.header_oop == header_oop && as->e.bc_len == bc_len) {
            if ((as->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) != 0U) {
                const LLVMIRAotSlotMeta *am = LLVMIR_AOT_META((uint32_t)idx);
                if (am->compiled_epoch == g_aot_epoch && lit_hash != 0ULL && am->lit_hash == lit_hash) {
                    return 1;
                }
                continue;
            }
            if ((as->e.flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U) {
                const LLVMIRAotSlotMeta *am = LLVMIR_AOT_META((uint32_t)idx);
                if (am->compiled_epoch == g_become_epoch && lit_hash != 0ULL && am->lit_hash == lit_hash) {
                    return 1;
                }
                continue;
            }
            return 1;
        }
    }
    return 0;
}

static int32_t
llvmir_aot_lookup_index_ro(Oop m)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!g_aot_htab || g_aot_live == 0U || !m || !OOP_IS_PTR(m)) return -1;
    uint64_t hd = 0ULL;
    uint32_t bc_len = 0U;
    const uint8_t *bc = NULL;
    if (!llvmir_aot_extract_method_meta((uintptr_t)m, &hd, &bc_len, &bc)) return -1;
    if (bc_len > g_aot_max_bclen) return -1;
    /* 4096-bit mutable Bloom prefilter on (header_oop, bc_len, bc[0]):
     * rejects >99% of non-AOT methods in 4 ALU ops before hashing bc_len bytes. */
    if (!llvmir_aot_bloom_test(hd, bc_len, bc[0])) {
        return -1;
    }
    uint64_t h = llvmir_aot_fnv1a_64(hd, bc_len, bc);
    uint32_t start = (uint32_t)(h & g_aot_htab_mask);
    int32_t non_spec_idx = -1;
    int has_active_spec = (g_aot_spec_max_epoch != 0ULL && g_aot_spec_max_epoch == g_aot_epoch)
                       || (g_aot_lit_keyed_count > 0U && g_aot_lit_keyed_max_become_epoch == g_become_epoch);
    int lit_hash_ready = 0;
    uint64_t m_lit_hash = 0ULL;
    for (uint32_t step = 0U; step < g_aot_htab_size; step++) {
        uint32_t pos = (start + step) & g_aot_htab_mask;
        int32_t idx = g_aot_htab[pos];
        if (idx == -1) break;
        if (idx == -2) continue;
        const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)idx);
        if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
            && as->e.hash == h && as->e.header_oop == hd && as->e.bc_len == bc_len
            && as->e.bc_bytes != NULL && memcmp(bc, as->e.bc_bytes, bc_len) == 0) {
            if ((as->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) != 0U) {
                const LLVMIRAotSlotMeta *am = LLVMIR_AOT_META((uint32_t)idx);
                if (am->compiled_epoch != g_aot_epoch) {
                    continue;
                }
                if (!lit_hash_ready) {
                    m_lit_hash = llvmir_aot_compute_lit_hash(m);
                    lit_hash_ready = 1;
                }
                if (m_lit_hash != 0ULL && am->lit_hash == m_lit_hash) {
                    return idx;
                }
                continue;
            }
            if ((as->e.flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U) {
                const LLVMIRAotSlotMeta *am = LLVMIR_AOT_META((uint32_t)idx);
                if (am->compiled_epoch != g_become_epoch) {
                    continue;
                }
                if (!lit_hash_ready) {
                    m_lit_hash = llvmir_aot_compute_lit_hash(m);
                    lit_hash_ready = 1;
                }
                if (m_lit_hash != 0ULL && am->lit_hash == m_lit_hash) {
                    return idx;
                }
                continue;
            }
            if (!has_active_spec) {
                return idx;
            }
            if (non_spec_idx < 0) {
                non_spec_idx = idx;
            }
        }
    }
    return non_spec_idx;
}

static int32_t
llvmir_aot_lookup_index(Oop m)
{
    int32_t idx = llvmir_aot_lookup_index_ro(m);
    if (idx >= 0) {
        g_aot_stat_matches++;
        llvmir_aot_mark_seen(m);
        llvmir_aot_observe_eden_if_in_eden(m);
#ifdef LLVM_IR_JIT
        llvmir_jit_mark_seen(m);
#endif
    }
    return idx;
}

static inline void
llvmir_aot_clear_ksel(void)
{
    memset(llvmir_aot_ksel, 0, sizeof(llvmir_aot_ksel));
}

static inline void
llvmir_aot_clear_fast_flags(void)
{
    g_aot_fast_flags_epoch = 0ULL;
    g_aot_fast_flags = 0U;
    g_aot_sel_flags  = 0U;
    llvmir_aot_clear_ksel();
    g_aot_assoc_ci = 0xFFFFFFFFU;
    g_aot_arr_ci   = 0xFFFFFFFFU;
    g_aot_barr_ci  = 0xFFFFFFFFU;
    g_aot_bstr_ci  = 0xFFFFFFFFU;
    g_aot_f32_ci   = 0xFFFFFFFFU;
    g_aot_f64_ci   = 0xFFFFFFFFU;
    g_aot_word_ci  = 0xFFFFFFFFU;
    g_aot_word_rej_cnt = 0U;
    g_aot_bitxor_sel   = 0;
    g_aot_bitxor_fgc   = -1;
    g_aot_dict_ci = 0U;
    g_aot_assoc_kv_mask = 0U;
    g_aot_arr_ops_mask = 0U;
    g_hot_state_gen++;
}

static void
llvmir_aot_evict_stale_speculative_caches(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    g_aot_spec_max_epoch = 0ULL;
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + 7]) {
#ifdef LLVM_IR_JIT
            uint32_t w13 = ((uint32_t *)&GIV(methodCache)[i])[13];
            if ((w13 & LLVMIR_AOT_W13_FLAG) != 0U) {
                uint32_t aidx = w13 & LLVMIR_AOT_W13_IDX_MASK;
                if (aidx < g_aot_count) {
                    const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT(aidx);
                    if ((as->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) != 0U
                        && LLVMIR_AOT_META(aidx)->compiled_epoch != g_aot_epoch) {
                        GIV(methodCache)[i + 7] = 0;
                        ((uint32_t *)&GIV(methodCache)[i])[13] = (uint32_t)LLVMIR_JIT_THRESHOLD;
                    }
                }
            }
#else
            GIV(methodCache)[i + 7] = 0;
            ((uint32_t *)&GIV(methodCache)[i])[13] = 0U;
#endif
        }
    }
#ifdef LLVM_IR_JIT
    llvmir_jit_evict_speculative_caches();
#endif
}

static inline void
llvmir_aot_check_spec_epoch_bump(void)
{
    if (__builtin_expect(g_aot_spec_max_epoch != 0ULL && g_aot_spec_max_epoch < g_aot_epoch, 0)) {
        llvmir_aot_evict_stale_speculative_caches();
    }
}

static inline void
llvmir_aot_bump_epoch_newspace(void)
{
    /* NewSpace method cannot be cached in OldSpace-only g_aot_fast_flags:
     * advance fast-flags epoch alongside g_aot_epoch so valid OldSpace flags aren't rescanned. */
    if (g_aot_fast_flags_epoch == g_aot_epoch) {
        g_aot_epoch++;
        g_aot_fast_flags_epoch = g_aot_epoch;
    } else {
        g_aot_epoch++;
    }
    llvmir_aot_check_spec_epoch_bump();
    g_aot_stat_invals++;
}

static void
llvmir_aot_invalidate_all(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    g_aot_epoch++;
    llvmir_aot_check_spec_epoch_bump();
    llvmir_aot_clear_fast_flags();
    llvmir_clean_closure_invalidate(0);
    llvmir_mm_flush_cache();
    g_aot_stat_invals++;
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + 7]) {
#ifdef LLVM_IR_JIT
            if (((int32_t *)&GIV(methodCache)[i])[13] < 0) {
                GIV(methodCache)[i + 7] = 0;
                ((uint32_t *)&GIV(methodCache)[i])[13] = (uint32_t)LLVMIR_JIT_THRESHOLD;
            }
#else
            GIV(methodCache)[i + 7] = 0;
            ((uint32_t *)&GIV(methodCache)[i])[13] = 0U;
#endif
        }
    }
}

static inline int
llvmir_aot_is_seen_or_old(Oop m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    usqInt mu = (usqInt)m;
    if (mu >= GIV(memoryMap)->newSpaceStart && mu < GIV(memoryMap)->newSpaceEnd) {
        if (llvmir_aot_is_unobserved_eden(m)) {
            return 0;
        }
        if (GIV(statScavenges) == g_aot_bloom_scav
            && GIV(statFullGCs) == g_aot_bloom_fgc
            && !llvmir_aot_maybe_seen(m)) {
            return 0;
        }
    }
    return 1;
}

static void
llvmir_aot_flush_method(sqInt methodOop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    usqInt mu = (usqInt)methodOop;
    int in_newspace = (mu >= GIV(memoryMap)->newSpaceStart && mu < GIV(memoryMap)->newSpaceEnd);
    if (in_newspace) {
        if (llvmir_aot_is_unobserved_eden((Oop)methodOop)) {
            return;
        }
        if (GIV(statScavenges) != g_aot_bloom_scav || GIV(statFullGCs) != g_aot_bloom_fgc) {
            llvmir_aot_sync_bloom_gc();
        }
        int seen = llvmir_aot_maybe_seen((Oop)methodOop);
        llvmir_aot_bump_epoch_newspace();
        if (!seen) {
            return;
        }
    } else {
        g_aot_epoch++;
        llvmir_aot_check_spec_epoch_bump();
        llvmir_aot_clear_fast_flags();
        llvmir_clean_closure_invalidate(0);
        g_aot_stat_invals++;
    }
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheMethod] == methodOop) {
            GIV(methodCache)[i + MethodCacheSelector] = 0;
            GIV(methodCache)[i + 7] = 0;
            ((uint32_t *)&GIV(methodCache)[i])[13] = 0U;
        }
    }
}

static void
llvmir_aot_flush_selector(void)
{
    g_aot_epoch++;
    llvmir_aot_check_spec_epoch_bump();
    llvmir_aot_clear_fast_flags();
    llvmir_clean_closure_invalidate(0);
    g_aot_stat_invals++;
}

static void
llvmir_aot_check_first_call(LLVMIRHotState *st, char *caller_fp)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    char *nfp = GIV(framePointer);
    if (nfp == caller_fp) return;
    Oop nm = (Oop)GIV(method);
    if (!OOP_IS_PTR(nm)) return;
    llvmir_aot_observe_eden_if_in_eden(nm);
    /* Only intercept fresh unmarried non-block CompiledMethod frames with a non-NULL caller on same StackPage */
    if (*(void **)nfp == NULL) return;
    if (*(uint8_t *)(nfp - 22) != 0U || *(uint8_t *)(nfp - 21) != 0U) return;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)nm + 8);
    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    if (GIV(instructionPointer) != (char *)(uintptr_t)nm + bc_start) return;
    int32_t aidx = llvmir_aot_lookup_index(nm);
    if (aidx >= 0) {
        LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
        if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
            && (as->e.flags & 7U) != 0U && as->e.aot_fn != NULL) {
            as->hits++;
            st->aotOutEntry = as->e.aot_fn;
            st->aotOutPc = 0U;
            st->aotOutEpoch = g_aot_epoch;
            g_aot_stat_first_calls++;
        }
    }
}

/* Check if the active frame can OSR-enter Pass 3 AOT at its current bytecode PC
 * (used on back-edge events and WebAssembly 20ms slice resume!).
 * Married frames and base frames are safe here because LLVMAOTProfileCompiler routes
 * any start_pc not in osr_pcs straight to osr_miss (returning AOT_BAILOUT_SENTINEL=7),
 * seeds may_be_married from all osr_pcs, and checks (hasContext == 0 && callerFP != NULL)
 * in vm_return_method before fast-returning (otherwise calling llvmir_rt_return and
 * returning 7 so callers only pop unmarried, non-base frames). */
static void
llvmir_aot_check_osr(LLVMIRHotState *st)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    char *nfp = st->out_fp;
    if (!nfp) return;
    if (*(uint8_t *)(nfp - 21) != 0U) return; /* must not be a block frame */
    Oop nm = st->out_method;
    if (!OOP_IS_PTR(nm)) return;
    llvmir_aot_observe_eden_if_in_eden(nm);
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)nm + 8);
    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    uintptr_t ip_u = (uintptr_t)st->out_ip;
    uintptr_t bc0_u = (uintptr_t)nm + (uintptr_t)bc_start;
    if (ip_u < bc0_u) return;
    uintptr_t rel_pc = ip_u - bc0_u;
    if (rel_pc >= (uintptr_t)g_aot_max_bclen) return;
    int32_t aidx = llvmir_aot_lookup_index(nm);
    if (aidx >= 0) {
        LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
        if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
            && (as->e.flags & 1U) != 0U && as->e.aot_fn != NULL
            && rel_pc < (uintptr_t)as->e.bc_len) {
            as->hits++;
            st->aotOutEntry = as->e.aot_fn;
            st->aotOutPc = (uint32_t)rel_pc;
            st->aotOutEpoch = g_aot_epoch;
            g_aot_stat_osr_entries++;
        }
    }
}
#endif

#ifdef LLVM_IR_JIT
#define LLVMIR_JIT_MEGA_SIZE     4096U
#define LLVMIR_JIT_MEGA_SETS     (LLVMIR_JIT_MEGA_SIZE / 2U)
#define LLVMIR_JIT_MEGA_SET_MASK (LLVMIR_JIT_MEGA_SETS - 1U)
typedef struct LLVMIRMegaEntry {
    Oop       selector;      /* offset 0  */
    uint32_t  class_tag;     /* offset 8  */
    uint32_t  nargs;         /* offset 12 */
    Oop       callee_method; /* offset 16 */
    void     *target_entry;  /* offset 24 */
} LLVMIRMegaEntry;           /* 32 bytes  */
LLVMIR_CHECK_IS(sizeof(LLVMIRMegaEntry), 32);
LLVMIR_CHECK_IS(offsetof(LLVMIRMegaEntry, class_tag), 8);
LLVMIR_CHECK_IS(offsetof(LLVMIRMegaEntry, nargs), 12);
LLVMIR_CHECK_IS(LLVMIR_JIT_MEGA_SET_MASK, 2047);

static LLVMIRRetMapEntry  g_jit_ret_map[LLVMIR_RETMAP_SIZE] __attribute__((aligned(64)));
static LLVMIRJitMtblEntry g_jit_mtbl[LLVMIR_JIT_MTBL_SIZE]  __attribute__((aligned(64)));
static LLVMIRMegaEntry    g_jit_mega_cache[LLVMIR_JIT_MEGA_SIZE] __attribute__((aligned(64)));
static uint32_t           g_jit_blk_cnts[LLVMIR_BLK_CNT_SIZE] __attribute__((aligned(64)));
static uint32_t           g_jit_eq_ident_cls[256] __attribute__((aligned(64)));
static uint32_t           g_jit_fc_arr_at  = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_bstr_at = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_barr_at = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_arr_ap  = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_bstr_ap = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_barr_ap = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_bsym_eq = 0xFFFFFFFFU;
/* Class whose #at: / #at:put: is primitiveIntegerAt / primitiveIntegerAtPut on 32-bit elements
 * (IntegerArray). Its classIndex is not fixed, so it is learned from the methodCache entry when
 * the megamorphic cache is filled. The value is compared with the header masked by format (odd bit
 * dropped), classIndex and, for #at:put:, the immutable bit. */
#define LLVMIR_INT32_CLASS_MATCH(ci) ((10U << SPUR_FORMAT_SHIFT) | (ci))
static uint32_t           g_jit_fc_i32_at  = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_i32_ap  = 0xFFFFFFFFU;
static uint32_t           g_jit_i32_mega_set[2]; /* mega cache sets to refill after an invalidation */
static uint32_t           g_jit_fc_barr_sz = 0xFFFFFFFFU;
static uint32_t           g_jit_fc_char_eq = 0U;
static uint32_t           g_jit_fc_char_ne_ok = 0U;

static inline void
llvmir_jit_invalidate_fast_classes(void)
{
    g_jit_fc_arr_at  = 0xFFFFFFFFU;
    g_jit_fc_bstr_at = 0xFFFFFFFFU;
    g_jit_fc_barr_at = 0xFFFFFFFFU;
    g_jit_fc_arr_ap  = 0xFFFFFFFFU;
    g_jit_fc_bstr_ap = 0xFFFFFFFFU;
    g_jit_fc_barr_ap = 0xFFFFFFFFU;
    g_jit_fc_bsym_eq = 0xFFFFFFFFU;
    /* Drop the mega cache set as well: the next send refills it and learns the class again. */
    if (g_jit_fc_i32_at != 0xFFFFFFFFU) {
        memset(&g_jit_mega_cache[g_jit_i32_mega_set[0] * 2U], 0, 2U * sizeof(LLVMIRMegaEntry));
        g_jit_fc_i32_at = 0xFFFFFFFFU;
    }
    if (g_jit_fc_i32_ap != 0xFFFFFFFFU) {
        memset(&g_jit_mega_cache[g_jit_i32_mega_set[1] * 2U], 0, 2U * sizeof(LLVMIRMegaEntry));
        g_jit_fc_i32_ap = 0xFFFFFFFFU;
    }
    g_jit_fc_barr_sz = 0xFFFFFFFFU;
    g_jit_fc_char_eq = 0U;
    g_jit_fc_char_ne_ok = 0U;
    memset(g_jit_eq_ident_cls, 0, sizeof(g_jit_eq_ident_cls));
    g_hot_state_gen++;
}
static uint8_t            g_jit_prof_enabled = 0;
static uint64_t           g_jit_prof_generic_op[256];
static uint64_t           g_jit_prof_arith_op[256];
static uint64_t           g_jit_prof_arith_tags[64];
static uint64_t           g_jit_prof_send_miss = 0;
static uint64_t           g_jit_prof_exec_method = 0;
static uint64_t           g_jit_prof_call_prim = 0;
static uint64_t           g_jit_prof_call_prim_quick = 0;
static uint64_t           g_jit_prof_return_miss = 0;
static uint64_t           g_jit_prof_rm_no_jm    = 0;
static uint64_t           g_jit_prof_rm_no_pc    = 0;
static uint64_t           g_jit_prof_rm_healed   = 0;

static void  llvmir_jit_prof_record_prim(Oop sel, Oop callee_m, sqIntptr_t pf, uint32_t nargs, int from_pic);
static void  llvmir_jit_prof_record_pic_cat(int cat);
static void  llvmir_jit_prof_record_decline(const char *reason, uint32_t op);

static void *llvmir_jit_lookup_code(Oop m);
static void  llvmir_jit_try_osr(LLVMIRHotState *st, int allow_compile);
static inline int llvmir_jit_try_resume_after_arith(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method);
static void  llvmir_jit_tick_generic_activation(LLVMIRHotState *st);
static void  llvmir_jit_try_retmap_after_prim(LLVMIRHotState *st, char *caller_ip);
static void  llvmir_jit_flush_all(void);
static void  llvmir_jit_flush_all_gc(void);
static void  llvmir_jit_on_scavenge(void);
/* Seen-method tracking:
 * - OldSpace/PermSpace: 256 Kbit Bloom filter (3 hashes, <0.01% FP at 10k methods).
 * - NewSpace: exact 256-slot open-addressed set cleared on every scavenge (0.000% FP!),
 *   preventing OpalCompiler's ~19k NewSpace CompiledMethod writes from triggering bogus
 *   O(N_methods * N_pics) PIC scans & fast-class cache wipes. */
#define LLVMIR_JIT_NS_SEEN_SIZE 256U
#define LLVMIR_JIT_NS_SEEN_MASK (LLVMIR_JIT_NS_SEEN_SIZE - 1U)
static uint64_t           g_jit_seen_bloom[4096] __attribute__((aligned(64)));
static Oop                g_jit_ns_seen[LLVMIR_JIT_NS_SEEN_SIZE];
static uint16_t           g_jit_ns_seen_cnt = 0;
static uint8_t            g_jit_ns_seen_overflow = 0;
static inline void
llvmir_jit_ns_seen_clear(void)
{
    if (g_jit_ns_seen_cnt != 0U || g_jit_ns_seen_overflow != 0U) {
        memset(g_jit_ns_seen, 0, sizeof(g_jit_ns_seen));
        g_jit_ns_seen_cnt = 0U;
        g_jit_ns_seen_overflow = 0U;
    }
}
static inline void
llvmir_jit_mark_seen(Oop m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (m == 0) return;
    usqInt u = (usqInt)m;
    if (GIV(memoryMap) && u >= GIV(memoryMap)->newSpaceStart && u < GIV(memoryMap)->newSpaceEnd) {
        if (!g_jit_ns_seen_overflow) {
            uint32_t pos = (uint32_t)(((uint64_t)m >> 4) * 2654435761ULL) & LLVMIR_JIT_NS_SEEN_MASK;
            for (uint32_t s = 0; s < LLVMIR_JIT_NS_SEEN_SIZE; s++) {
                uint32_t idx = (pos + s) & LLVMIR_JIT_NS_SEEN_MASK;
                if (g_jit_ns_seen[idx] == m) goto mark_bloom;
                if (g_jit_ns_seen[idx] == 0) {
                    if (g_jit_ns_seen_cnt < 192U) {
                        g_jit_ns_seen[idx] = m;
                        g_jit_ns_seen_cnt++;
                    } else {
                        g_jit_ns_seen_overflow = 1U;
                    }
                    goto mark_bloom;
                }
            }
            g_jit_ns_seen_overflow = 1U;
        }
    }
mark_bloom:;
    uint64_t k = (uint64_t)m >> 4;
    uint32_t b1 = (uint32_t)(k & 262143ULL);
    uint32_t b2 = (uint32_t)(((k * 2654435761ULL) >> 14) & 262143ULL);
    uint32_t b3 = (uint32_t)(((k * 11400714819323198485ULL) >> 46) & 262143ULL);
    g_jit_seen_bloom[b1 >> 6] |= (1ULL << (b1 & 63U));
    g_jit_seen_bloom[b2 >> 6] |= (1ULL << (b2 & 63U));
    g_jit_seen_bloom[b3 >> 6] |= (1ULL << (b3 & 63U));
}
static inline int
llvmir_jit_maybe_seen(Oop m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (m == 0) return 0;
    usqInt u = (usqInt)m;
    if (GIV(memoryMap) && u >= GIV(memoryMap)->newSpaceStart && u < GIV(memoryMap)->newSpaceEnd
        && !g_jit_ns_seen_overflow) {
        if (g_jit_ns_seen_cnt == 0U) return 0;
        uint32_t pos = (uint32_t)(((uint64_t)m >> 4) * 2654435761ULL) & LLVMIR_JIT_NS_SEEN_MASK;
        for (uint32_t s = 0; s < LLVMIR_JIT_NS_SEEN_SIZE; s++) {
            uint32_t idx = (pos + s) & LLVMIR_JIT_NS_SEEN_MASK;
            Oop cur = g_jit_ns_seen[idx];
            if (cur == m) return 1;
            if (cur == 0) return 0;
        }
        return 0;
    }
    uint64_t k = (uint64_t)m >> 4;
    uint32_t b1 = (uint32_t)(k & 262143ULL);
    uint32_t b2 = (uint32_t)(((k * 2654435761ULL) >> 14) & 262143ULL);
    uint32_t b3 = (uint32_t)(((k * 11400714819323198485ULL) >> 46) & 262143ULL);
    return (((g_jit_seen_bloom[b1 >> 6] >> (b1 & 63U))
             & (g_jit_seen_bloom[b2 >> 6] >> (b2 & 63U))
             & (g_jit_seen_bloom[b3 >> 6] >> (b3 & 63U))) & 1ULL) != 0;
}
static void  llvmir_jit_flush_method(sqInt methodOop);
static void  llvmir_jit_flush_method_on_write(sqInt methodOop);
static void  llvmir_jit_flush_selector(sqInt selectorOop);
static void
llvmir_jit_record_fast_class(sqIntptr_t *e, usqInt m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!GIV(specialObjectsOop)) return;
    /* All standard Array/ByteString/ByteArray/ByteSymbol/Object/Character methods live in
     * OldSpace/PermSpace; never promote a NewSpace method into fast-class caches (closes
     * any scavenge-movement + Bloom-filter invalidation window!). */
    if (OOP_IS_PTR((Oop)m)
        && m >= GIV(memoryMap)->newSpaceStart
        && m < GIV(memoryMap)->newSpaceEnd) {
        return;
    }
    Oop spls = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + SpecialSelectors * 8U));
    if (spls == 0 || !OOP_IS_PTR(spls)) return;
    Oop sel = (Oop)e[MethodCacheSelector];
    uint32_t cls = (uint32_t)e[MethodCacheClass];
    sqIntptr_t pf = e[MethodCachePrimFunction];
    uint32_t *w = (uint32_t *)e;
    Oop sel_at    = *(Oop *)((char *)(uintptr_t)spls + 8U + 16U * 16U);
    Oop sel_atput = *(Oop *)((char *)(uintptr_t)spls + 8U + 17U * 16U);
    Oop sel_size  = *(Oop *)((char *)(uintptr_t)spls + 8U + 18U * 16U);
    Oop sel_eq    = *(Oop *)((char *)(uintptr_t)spls + 8U + 6U  * 16U);
    Oop sel_ne    = *(Oop *)((char *)(uintptr_t)spls + 8U + 7U  * 16U);
    if (sel == sel_at) {
        if (cls == SPUR_CLASS_ARRAY_IDX && pf == (sqIntptr_t)primitiveAt) {
            if (g_jit_fc_arr_at != SPUR_CLASS_ARRAY_IDX) { g_jit_fc_arr_at = SPUR_CLASS_ARRAY_IDX; g_hot_state_gen++; }
        } else if (cls == SPUR_CLASS_BYTESTRING_IDX && pf == (sqIntptr_t)primitiveStringAt) {
            if (g_jit_fc_bstr_at != SPUR_CLASS_BYTESTRING_IDX) { g_jit_fc_bstr_at = SPUR_CLASS_BYTESTRING_IDX; g_hot_state_gen++; }
        } else if (cls == SPUR_CLASS_BYTEARRAY_IDX && pf == (sqIntptr_t)primitiveAt) {
            if (g_jit_fc_barr_at != SPUR_CLASS_BYTEARRAY_IDX) { g_jit_fc_barr_at = SPUR_CLASS_BYTEARRAY_IDX; g_hot_state_gen++; }
        }
    } else if (sel == sel_atput) {
        if (cls == SPUR_CLASS_ARRAY_IDX && pf == (sqIntptr_t)primitiveAtPut) {
            if (g_jit_fc_arr_ap != SPUR_CLASS_ARRAY_IDX) { g_jit_fc_arr_ap = SPUR_CLASS_ARRAY_IDX; g_hot_state_gen++; }
        } else if (cls == SPUR_CLASS_BYTESTRING_IDX && pf == (sqIntptr_t)primitiveStringAtPut) {
            if (g_jit_fc_bstr_ap != SPUR_CLASS_BYTESTRING_IDX) { g_jit_fc_bstr_ap = SPUR_CLASS_BYTESTRING_IDX; g_hot_state_gen++; }
        } else if (cls == SPUR_CLASS_BYTEARRAY_IDX && pf == (sqIntptr_t)primitiveAtPut) {
            if (g_jit_fc_barr_ap != SPUR_CLASS_BYTEARRAY_IDX) { g_jit_fc_barr_ap = SPUR_CLASS_BYTEARRAY_IDX; g_hot_state_gen++; }
        }
    } else if (sel == sel_size) {
        if (cls == SPUR_CLASS_BYTEARRAY_IDX && pf == (sqIntptr_t)primitiveSize) {
            if (g_jit_fc_barr_sz != SPUR_CLASS_BYTEARRAY_IDX) { g_jit_fc_barr_sz = SPUR_CLASS_BYTEARRAY_IDX; g_hot_state_gen++; }
        }
    } else if (sel == sel_eq) {
        if (cls == 2U && pf == (sqIntptr_t)primitiveIdentical) {
            uint32_t nv = 1U | (g_jit_fc_char_ne_ok ? 2U : 0U);
            if (g_jit_fc_char_eq != nv) { g_jit_fc_char_eq = nv; g_hot_state_gen++; }
            g_jit_eq_ident_cls[2] = 2U;
        } else if (cls != 0U && cls != SPUR_FWD_PUN && cls != SPUR_CLASS_FLOAT_IDX) {
            if (pf == (sqIntptr_t)primitiveIdentical) {
                g_jit_eq_ident_cls[cls & 255U] = cls;
            } else if (pf == 0 && w[11] == 0U && ((w[12] >> 8) & 255U) == 1U && OOP_IS_PTR(m)) {
                uint32_t mfmt = (uint32_t)(((usqInt)longAt(m) >> 24) & 31U);
                uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
                if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
                uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
                uint32_t bcs = w[10];
                if (mbytes >= (uint64_t)bcs + 4ULL) {
                    const uint8_t *bc = (const uint8_t *)(uintptr_t)m + bcs;
                    /* Exact Object>>= (`^ self == anObject`): [76, 64, 118, 92] */
                    if (bc[0] == 76U && bc[1] == 64U && bc[2] == 118U && bc[3] == 92U) {
                        g_jit_eq_ident_cls[cls & 255U] = cls;
                    } else if (OOP_IS_PTR(sel)
                               && cls == ((*(uint32_t *)(uintptr_t)sel) & SPUR_CLASS_INDEX_MASK)
                               && mbytes >= (uint64_t)bcs + 14ULL
                               && bc[0] == 76U && bc[1] == 64U && bc[2] == 118U
                               && bc[3] == 192U && bc[4] == 89U && bc[5] == 79U && bc[6] == 216U) {
                        /* Exact ByteSymbol>>= fast prefix:
                         * self == aSymbol ifTrue: [^true]. self class == aSymbol class ifTrue: [^false]. */
                        Oop sel_cls = *(Oop *)((char *)(uintptr_t)spls + 8U + 23U * 16U);
                        Oop lit0 = *(Oop *)((char *)(uintptr_t)m + 16U);
                        int ok_cls_chk =
                            (bc[7] == 76U && bc[8] == 119U && bc[9] == 64U && bc[10] == 119U
                             && bc[11] == 118U && bc[12] == 192U && bc[13] == 90U)
                            || (bc[7] == 76U && bc[8] == 128U && bc[9] == 64U && bc[10] == 128U
                                && bc[11] == 118U && bc[12] == 192U && bc[13] == 90U
                                && lit0 == sel_cls);
                        if (ok_cls_chk && g_jit_fc_bsym_eq != cls) {
                            g_jit_fc_bsym_eq = cls;
                            g_hot_state_gen++;
                        }
                    }
                }
            }
        }
    } else if (sel == sel_ne && cls == 2U) {
        if (pf == (sqIntptr_t)primitiveNotEqual) {
            g_jit_fc_char_ne_ok = 1U;
            if ((g_jit_fc_char_eq & 2U) == 0U) { g_jit_fc_char_eq |= 2U; g_hot_state_gen++; }
        } else if (pf == 0 && w[11] == 0U && ((w[12] >> 8) & 255U) == 1U && OOP_IS_PTR(m)) {
            uint32_t mfmt = (uint32_t)(((usqInt)longAt(m) >> 24) & 31U);
            uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
            if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
            uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
            uint32_t bcs = w[10];
            if (mbytes >= (uint64_t)bcs + 6ULL) {
                const uint8_t *bc = (const uint8_t *)(uintptr_t)m + bcs;
                /* Exact Object>>~= (`^ (self = anObject) == false`): [76, 64, 102, 78, 118, 92] */
                if (bc[0] == 76U && bc[1] == 64U && bc[2] == 102U
                    && bc[3] == 78U && bc[4] == 118U && bc[5] == 92U) {
                    g_jit_fc_char_ne_ok = 1U;
                    if ((g_jit_fc_char_eq & 1U) && (g_jit_fc_char_eq & 2U) == 0U) {
                        g_jit_fc_char_eq |= 2U;
                        g_hot_state_gen++;
                    }
                }
            }
        }
    }
}

static void
llvmir_jit_promote_mc(Oop sel, uint32_t cls)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!cls || cls == SPUR_FWD_PUN) return;
    uint32_t h = LLVMIR_MCHASH((uint32_t)sel, cls);
    for (int p = 0; p < 3; p++) {
        sqIntptr_t *e = &GIV(methodCache)[(h >> p) & MethodCacheMask];
        if ((Oop)e[MethodCacheSelector] == sel && (uint32_t)e[MethodCacheClass] == cls) {
            llvmir_jit_record_fast_class(e, (usqInt)e[MethodCacheMethod]);
            return;
        }
    }
}
#endif

static inline uint64_t
llvmir_compute_point_header(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!GIV(specialObjectsOop)) return 0ULL;
    Oop clsObj = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + ClassPoint * 8U));
    if (!OOP_IS_PTR(clsObj)) return 0ULL;
    uint32_t ci = (*(uint32_t *)((char *)(uintptr_t)clsObj + 4)) & SPUR_CLASS_INDEX_MASK;
    if (ci == 0U || ci == SPUR_FWD_PUN) return 0ULL;
    uint64_t spec = *(uint64_t *)((char *)(uintptr_t)clsObj + 24);
    if (!OOP_IS_SMI(spec)) return 0ULL;
    uint32_t fmt = (uint32_t)((spec >> 19) & SPUR_FORMAT_MASK);
    uint32_t nfixed = (uint32_t)((spec >> 3) & 0xFFFFULL);
    if (fmt != 1U || nfixed != 2U) return 0ULL;
    Oop roots = (Oop)GIV(hiddenRootsObj);
    if (!OOP_IS_PTR(roots)) return 0ULL;
    Oop page = *(Oop *)((char *)(uintptr_t)roots + 8U + (size_t)(ci >> SPUR_CLASS_TABLE_MAJOR_SHIFT) * 8U);
    if (page == (Oop)GIV(nilObj) || !OOP_IS_PTR(page)) return 0ULL;
    Oop tblCls = *(Oop *)((char *)(uintptr_t)page + 8U + (size_t)(ci & SPUR_CLASS_TABLE_MINOR_MASK) * 8U);
    if (tblCls != clsObj) return 0ULL;
    return (2ULL << SPUR_NUM_SLOTS_SHIFT) | ((uint64_t)fmt << SPUR_FORMAT_SHIFT) | (uint64_t)ci;
}

static inline uint64_t
llvmir_cached_point_header(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop pt_cls = GIV(specialObjectsOop)
        ? (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8 + ClassPoint * 8))
        : 0;
    if (__builtin_expect(g_point_hdr_become_ep == g_become_epoch
                         && g_point_hdr_fgc == GIV(statFullGCs)
                         && g_point_hdr_cls == pt_cls
                         && pt_cls != 0, 1)) {
        return g_point_hdr_cache;
    }
    g_point_hdr_cache     = llvmir_compute_point_header();
    g_point_hdr_become_ep = g_become_epoch;
    g_point_hdr_fgc       = GIV(statFullGCs);
    g_point_hdr_cls       = pt_cls;
    return g_point_hdr_cache;
}

static inline int
llvmir_aot_sym_eq(Oop sym, const char *s, size_t n)
{
    if (sym == 0 || !OOP_IS_PTR(sym)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)sym;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 16U || fmt > 23U) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)sym + 7);
    if (ns == 255ULL) ns = (*(uint64_t *)((char *)(uintptr_t)sym - 8)) & 0x00FFFFFFFFFFFFFFULL;
    uint64_t blen = ns * 8ULL - (uint64_t)(fmt & 7U);
    if (blen != (uint64_t)n) return 0;
    return memcmp((const char *)(uintptr_t)sym + 8, s, n) == 0;
}

/* Read-only Spur MethodDictionary lookup for fixed-class Reflectivity-safe verification.
 * Walks up the superclass chain without mutating any interpreter globals; returns 0 on any
 * forwarder, unexpected format, or missing selector. */
static Oop
llvmir_aot_lookup_method_ro(uint32_t class_idx, Oop selector)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (selector == 0 || !OOP_IS_PTR(selector) || !GIV(nilObj)) return 0;
    uint32_t sh = *(uint32_t *)(uintptr_t)selector;
    if ((sh & 0x3FFFF7U) == 0U) return 0;
    uint32_t hash = (uint32_t)(((*(uint64_t *)(uintptr_t)selector) >> 32) & 0x3FFFFFULL);
    if (hash == 0U) return 0;
    Oop nil_v = (Oop)GIV(nilObj);
    Oop cls = (Oop)classOrNilAtIndex((sqInt)class_idx);
    for (int depth = 0; depth < 24 && cls != 0 && OOP_IS_PTR(cls) && cls != nil_v; depth++) {
        uint32_t ch = *(uint32_t *)(uintptr_t)cls;
        if ((ch & 0x3FFFF7U) == 0U) return 0;
        uint32_t cfmt = (ch >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (cfmt > 5U) return 0;
        uint8_t cns = *(uint8_t *)((char *)(uintptr_t)cls + 7);
        if (cns < 2U) return 0;
        Oop md = *(Oop *)((char *)(uintptr_t)cls + 8U + MethodDictionaryIndex * 8U);
        if (md == 0 || !OOP_IS_PTR(md) || md == nil_v) return 0;
        uint32_t mdh = *(uint32_t *)(uintptr_t)md;
        if ((mdh & 0x3FFFF7U) == 0U) return 0;
        uint32_t mdfmt = (mdh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (mdfmt > 5U) return 0;
        uint64_t mdns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)md + 7);
        if (mdns == 255ULL) mdns = (*(uint64_t *)((char *)(uintptr_t)md - 8)) & 0x00FFFFFFFFFFFFFFULL;
        if (mdns <= (uint64_t)SelectorStart) return 0;
        uint64_t cap = mdns - (uint64_t)SelectorStart;
        if ((cap & (cap - 1ULL)) != 0ULL || cap > 65536ULL) return 0;
        uint64_t mask = cap - 1ULL;
        uint64_t idx = (uint64_t)hash & mask;
        for (uint64_t step = 0; step < cap; step++) {
            Oop k = *(Oop *)((char *)(uintptr_t)md + 8U + ((uint64_t)SelectorStart + idx) * 8U);
            if (k == selector) {
                Oop marr = *(Oop *)((char *)(uintptr_t)md + 8U + MethodArrayIndex * 8U);
                if (marr == 0 || !OOP_IS_PTR(marr)) return 0;
                uint32_t mah = *(uint32_t *)(uintptr_t)marr;
                if ((mah & 0x3FFFF7U) == 0U) return 0;
                uint64_t mans = (uint64_t)*(uint8_t *)((char *)(uintptr_t)marr + 7);
                if (mans == 255ULL) mans = (*(uint64_t *)((char *)(uintptr_t)marr - 8)) & 0x00FFFFFFFFFFFFFFULL;
                if (mans != cap) return 0;
                Oop found = *(Oop *)((char *)(uintptr_t)marr + 8U + idx * 8U);
                /* Reject NewSpace methods so g_aot_fast_flags & g_clean_closure_ci
                 * exclusively cache tenured OldSpace/PermSpace methods! */
                if (OOP_IS_PTR(found)
                    && (usqInt)found >= GIV(memoryMap)->newSpaceStart
                    && (usqInt)found < GIV(memoryMap)->newSpaceEnd) {
                    return 0;
                }
#ifdef LLVM_IR_JIT
                if (found != 0) llvmir_jit_mark_seen(found);
#endif
                return found;
            }
            if (k == nil_v) break;
            idx = (idx + 1ULL) & mask;
        }
        cls = *(Oop *)((char *)(uintptr_t)cls + 8U + SuperclassIndex * 8U);
    }
    return 0;
}

static uint32_t
llvmir_aot_method_prim_idx(Oop m)
{
    if (m == 0 || !OOP_IS_PTR(m)) return 0xFFFFFFFFU;
    uint32_t h = *(uint32_t *)(uintptr_t)m;
    if ((h & 0x3FFFF7U) == 0U) return 0xFFFFFFFFU;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_METHOD) return 0xFFFFFFFFU;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8);
    if ((hd >> 63) == 0ULL) return 0xFFFFFFFFU; /* require SistaV1 */
    if ((hd & SPUR_METHOD_HAS_PRIM_FLAG) == 0ULL) return 0U;
    uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
    if (ns == 255ULL) ns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
    uint64_t mbytes = 8ULL + ns * 8ULL - (uint64_t)(fmt & 7U);
    if (mbytes < (uint64_t)bcs + 3ULL) return 0xFFFFFFFFU;
    const uint8_t *bc = (const uint8_t *)(uintptr_t)m + bcs;
    if (bc[0] != 248U) return 0xFFFFFFFFU;
    return (uint32_t)bc[1] | ((uint32_t)bc[2] << 8);
}

static int
llvmir_class_is_full_closure_layout(uint32_t class_idx)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (class_idx == 0U || class_idx == SPUR_CLASS_FULL_CLOSURE_IDX || class_idx >= 0x400000U) return 0;
    Oop cls = (Oop)classOrNilAtIndex((sqInt)class_idx);
    if (cls == 0 || !OOP_IS_PTR(cls) || cls == (Oop)GIV(nilObj)) return 0;
    uint32_t ch = *(uint32_t *)(uintptr_t)cls;
    if ((ch & 0x3FFFF7U) == 0U) return 0;
    uint32_t cfmt = (ch >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (cfmt > 5U) return 0;
    uint8_t cns = *(uint8_t *)((char *)(uintptr_t)cls + 7);
    if (cns < 3U) return 0;
    Oop fmt_oop = *(Oop *)((char *)(uintptr_t)cls + 8U + InstanceSpecificationIndex * 8U);
    if (!OOP_IS_SMI(fmt_oop)) return 0;
    /* Exact match to FullBlockClosure: instSpec == 3 (indexable pointers) && instSize == 4 -> 196612 */
    int64_t fmt_val = fmt_oop >> 3;
    return ((fmt_val >> 16) == 3 && (fmt_val & 0xFFFF) == 4);
}

static void
llvmir_refresh_clean_closure_ci(LLVMIRHotState *st)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (g_clean_closure_ver_ep == g_clean_closure_epoch) {
        if (st) st->cleanClosureClassIdx = g_clean_closure_ci;
        return;
    }
    if (!GIV(specialObjectsOop) || !GIV(nilObj)) {
        if (st) st->cleanClosureClassIdx = 0U;
        return;
    }
    Oop spls = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + SpecialSelectors * 8U));
    if (spls == 0 || !OOP_IS_PTR(spls)) {
        if (st) st->cleanClosureClassIdx = 0U;
        return;
    }
    uint32_t prev_ci = g_clean_closure_ci;
    g_clean_closure_ver_ep = g_clean_closure_epoch;
    g_clean_closure_ci     = 0U;
    g_clean_closure_v2_ok  = 0U;
    uint32_t cand = g_clean_closure_cand_ci;
    if (cand != 0U && llvmir_class_is_full_closure_layout(cand)) {
        Oop sel_v0 = *(Oop *)((char *)(uintptr_t)spls + 8U + 25U * 16U);
        Oop sel_v1 = *(Oop *)((char *)(uintptr_t)spls + 8U + 26U * 16U);
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(cand, sel_v0)) == 207U
            && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(cand, sel_v1)) == 207U) {
            g_clean_closure_ci = cand;
            /* Check #value:value: if selector symbol is cached in methodCache */
            uint32_t vv_slot = g_clean_mc_slot_vv;
#ifdef LLVM_IR_AOT
            if (vv_slot >= (uint32_t)MethodCacheSize) vv_slot = g_aot_mc_slot_vv;
#endif
            if (vv_slot < (uint32_t)MethodCacheSize) {
                Oop sel_vv = (Oop)GIV(methodCache)[vv_slot + MethodCacheSelector];
                if (sel_vv != 0 && llvmir_aot_sym_eq(sel_vv, "value:value:", 12)
                    && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(cand, sel_vv)) == 207U) {
                    g_clean_closure_v2_ok = 1U;
                }
            }
        }
    }
    if (cand != 0U && g_clean_closure_ci == 0U) {
        /* Candidate failed verification (e.g., ConstantBlockClosure or user subclass):
         * remember rejected classIndex until next epoch so we never thrash on every fill! */
        if (g_clean_closure_rej_cnt < LLVMIR_CLEAN_REJ_MAX) {
            int already = 0;
            for (uint32_t i = 0; i < g_clean_closure_rej_cnt; i++) {
                if (g_clean_closure_rej[i] == cand) { already = 1; break; }
            }
            if (!already) g_clean_closure_rej[g_clean_closure_rej_cnt++] = cand;
        }
        g_clean_closure_cand_ci = 0U;
    }
    if (g_clean_closure_ci != prev_ci) {
        g_hot_state_gen++;
    }
    if (st) st->cleanClosureClassIdx = g_clean_closure_ci;
}

static inline void
llvmir_ensure_clean_closure_ci(LLVMIRHotState *st)
{
    if (__builtin_expect(g_clean_closure_ver_ep != g_clean_closure_epoch, 0)) {
        llvmir_refresh_clean_closure_ci(st);
    } else if (st) {
        st->cleanClosureClassIdx = g_clean_closure_ci;
    }
}

static void
llvmir_clean_closure_on_mc_fill(sqIntptr_t *e, usqInt m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqIntptr_t pf = e[MethodCachePrimFunction];
    if (pf != (sqIntptr_t)primitiveFullClosureValue) return;
    if (OOP_IS_PTR((Oop)m)
        && m >= GIV(memoryMap)->newSpaceStart
        && m < GIV(memoryMap)->newSpaceEnd) {
        return;
    }
    uint32_t cls = (uint32_t)e[MethodCacheClass];
    if (cls == 0U || cls == SPUR_CLASS_FULL_CLOSURE_IDX || cls >= 0x400000U) return;
    if (g_clean_closure_cand_ci == 0U) {
        for (uint32_t i = 0; i < g_clean_closure_rej_cnt; i++) {
            if (g_clean_closure_rej[i] == cls) return;
        }
        if (!llvmir_class_is_full_closure_layout(cls)) return;
        g_clean_closure_cand_ci = cls;
        g_clean_closure_ver_ep = 0ULL;
    }
    if (cls != g_clean_closure_cand_ci) return;
    uint32_t *w = (uint32_t *)e;
    uint32_t na = (w[12] >> 8) & 255U;
    Oop sel = (Oop)e[MethodCacheSelector];
    if (na == 2U && llvmir_aot_sym_eq(sel, "value:value:", 12)) {
        g_clean_mc_slot_vv = (uint32_t)(e - GIV(methodCache));
        if (g_clean_closure_ci == cls && !g_clean_closure_v2_ok) {
            g_clean_closure_v2_ok = 1U;
#ifdef LLVM_IR_AOT
            g_aot_fast_flags |= 128U;
            g_hot_state_gen++;
#endif
        }
    }
    if (g_clean_closure_ver_ep != g_clean_closure_epoch) {
        llvmir_refresh_clean_closure_ci(NULL);
    }
}

#ifdef LLVM_IR_AOT

static inline int
llvmir_aot_class_name_eq(Oop cls, const char *name, size_t n)
{
    if (cls == 0 || !OOP_IS_PTR(cls)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)cls;
    if ((h & 0x3FFFF7U) == 0U) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt > 5U) return 0;
    uint8_t ns = *(uint8_t *)((char *)(uintptr_t)cls + 7);
    if (ns < 7U) return 0;
    Oop sym = *(Oop *)((char *)(uintptr_t)cls + 8U + 6U * 8U); /* Class>>name (slot 6) */
    return llvmir_aot_sym_eq(sym, name, n);
}

static void llvmir_aot_record_fast_class(sqIntptr_t *e, usqInt m);

static uint32_t
llvmir_aot_verify_class_layout(Oop clsObj, uint32_t fmt_min, uint32_t fmt_max)
{
    if (clsObj == 0 || !OOP_IS_PTR(clsObj)) return 0xFFFFFFFFU;
    uint32_t ch = *(uint32_t *)(uintptr_t)clsObj;
    if ((ch & 0x3FFFF7U) == 0U) return 0xFFFFFFFFU;
    uint32_t cfmt = (ch >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (cfmt > 5U) return 0xFFFFFFFFU;
    uint8_t cns = *(uint8_t *)((char *)(uintptr_t)clsObj + 7);
    if (cns < 3U) return 0xFFFFFFFFU;
    uint32_t ci = (*(uint32_t *)((char *)(uintptr_t)clsObj + 4)) & SPUR_CLASS_INDEX_MASK;
    if (ci == 0U || ci == SPUR_FWD_PUN) return 0xFFFFFFFFU;
    uint64_t spec = *(uint64_t *)((char *)(uintptr_t)clsObj + 8U + InstanceSpecificationIndex * 8U);
    if (!OOP_IS_SMI(spec)) return 0xFFFFFFFFU;
    uint32_t fmt = (uint32_t)((spec >> 19) & SPUR_FORMAT_MASK);
    uint32_t nfixed = (uint32_t)((spec >> 3) & 0xFFFFULL);
    if (fmt < fmt_min || fmt > fmt_max || nfixed != 0U) return 0xFFFFFFFFU;
    if ((Oop)classOrNilAtIndex((sqInt)ci) != clsObj) return 0xFFFFFFFFU;
    return ci;
}

static Oop
llvmir_aot_spl_at(sqInt spl_idx)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop spl = (Oop)GIV(specialObjectsOop);
    if (spl == 0 || !OOP_IS_PTR(spl) || !GIV(nilObj) || spl_idx < 0) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)spl + 7);
    if (ns == 255ULL) ns = (*(uint64_t *)((char *)(uintptr_t)spl - 8)) & 0x00FFFFFFFFFFFFFFULL;
    if ((uint64_t)spl_idx >= ns) return 0;
    return (Oop)(*(usqInt *)((char *)(uintptr_t)spl + 8U + (size_t)spl_idx * 8U));
}

/* Reflectivity-safe verifier for Array / ByteArray / ByteString in specialObjectsArray:
 * returns the exact Spur64 classIndex ONLY when the class entry in hiddenRootsObj matches,
 * its instSpec/instSize match the expected layout, and read-only MethodDictionary lookups
 * confirm stock tenured at:/at:put:/size primitives (else 0xFFFFFFFFU). */
static uint32_t
llvmir_aot_verify_spl_class(
    sqInt spl_idx, uint32_t fmt_min, uint32_t fmt_max,
    Oop sel_at, uint32_t prim_at,
    Oop sel_atput, uint32_t prim_atput,
    Oop sel_size, uint32_t prim_size)
{
    Oop clsObj = llvmir_aot_spl_at(spl_idx);
    uint32_t ci = llvmir_aot_verify_class_layout(clsObj, fmt_min, fmt_max);
    if (ci == 0xFFFFFFFFU) return 0xFFFFFFFFU;
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_at)) != prim_at) return 0xFFFFFFFFU;
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_atput)) != prim_atput) return 0xFFFFFFFFU;
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_size)) != prim_size) return 0xFFFFFFFFU;
    return ci;
}

static int
llvmir_aot_verify_named_prim(Oop m, const char *mod, size_t mod_len, const char *fn, size_t fn_len)
{
    if (llvmir_aot_method_prim_idx(m) != 117U) return 0;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8U);
    uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if (nlits < 1U) return 0;
    Oop lit0 = *(Oop *)((char *)(uintptr_t)m + 16U);
    if (lit0 == 0 || !OOP_IS_PTR(lit0)) return 0;
    uint32_t lh = *(uint32_t *)(uintptr_t)lit0;
    if ((lh & 0x3FFFF7U) == 0U) return 0;
    uint32_t lfmt = (lh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (lfmt != 2U) return 0;
    uint64_t lns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)lit0 + 7);
    if (lns == 255ULL) lns = (*(uint64_t *)((char *)(uintptr_t)lit0 - 8)) & 0x00FFFFFFFFFFFFFFULL;
    if (lns < 2U) return 0;
    Oop e0 = *(Oop *)((char *)(uintptr_t)lit0 + 8U);
    Oop e1 = *(Oop *)((char *)(uintptr_t)lit0 + 16U);
    return llvmir_aot_sym_eq(e0, mod, mod_len) && llvmir_aot_sym_eq(e1, fn, fn_len);
}

static uint32_t
llvmir_aot_verify_f32_class(Oop sel_at, Oop sel_atput, Oop sel_size)
{
    Oop clsObj = llvmir_aot_spl_at(SPUR_CLASS_FLOAT32ARRAY_SPL_IDX);
    uint32_t ci = llvmir_aot_verify_class_layout(clsObj, 10U, 11U);
    if (ci == 0xFFFFFFFFU) return 0xFFFFFFFFU;
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_size)) != 62U) return 0xFFFFFFFFU;
    if (!llvmir_aot_verify_named_prim(
            llvmir_aot_lookup_method_ro(ci, sel_at), "FloatArrayPlugin", 16, "primitiveAt", 11)) {
        return 0xFFFFFFFFU;
    }
    if (!llvmir_aot_verify_named_prim(
            llvmir_aot_lookup_method_ro(ci, sel_atput), "FloatArrayPlugin", 16, "primitiveAtPut", 14)) {
        return 0xFFFFFFFFU;
    }
    if (!g_aot_f32_plugin_probed) {
        char mod[] = "FloatArrayPlugin";
        char fn_at[] = "primitiveAt";
        char fn_ap[] = "primitiveAtPut";
        g_aot_f32_plugin_ok = (ioLoadFunctionFrom(fn_at, mod) != NULL
                               && ioLoadFunctionFrom(fn_ap, mod) != NULL) ? 1 : 0;
        g_aot_f32_plugin_probed = 1;
    }
    if (!g_aot_f32_plugin_ok) {
        return 0xFFFFFFFFU;
    }
    return ci;
}

static int
llvmir_aot_match_at64_template(uint32_t ci, Oop m, uint32_t nargs)
{
    if (llvmir_aot_method_prim_idx(m) != 0U) return 0;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8U);
    uint32_t m_args  = (uint32_t)((hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    uint32_t m_temps = (uint32_t)((hd >> SPUR_METHOD_TEMP_SHIFT) & 63ULL);
    if (m_args != nargs || m_temps != nargs) return 0;
    uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    uint32_t mfmt = (uint32_t)(((*(uint32_t *)(uintptr_t)m) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
    uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
    if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
    uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
    if (mbytes <= (uint64_t)bcs + 5ULL) return 0;
    uint32_t bc_len = (uint32_t)(mbytes - (uint64_t)bcs - 5ULL);
    const uint8_t *bc = (const uint8_t *)(uintptr_t)m + bcs;
    uint32_t pos = 0U;
    /* pushReceiver (76), pushTemp 0 (64), pushOne (81), special - (97) */
    if (pos + 4U > bc_len) return 0;
    if (bc[pos] != 76U || bc[pos + 1U] != 64U || bc[pos + 2U] != 81U || bc[pos + 3U] != 97U) return 0;
    pos += 4U;
    /* push SmallInteger 8 (either pushLiteralConstant 32..63 holding SMI_FROM(8), or pushInt 232 8) */
    if (pos >= bc_len) return 0;
    if (bc[pos] >= 32U && bc[pos] <= 63U) {
        uint32_t li = (uint32_t)(bc[pos] - 32U);
        if (li >= nlits) return 0;
        if (*(Oop *)((char *)(uintptr_t)m + 16U + (size_t)li * 8U) != SMI_FROM(8)) return 0;
        pos += 1U;
    } else if (bc[pos] == 232U && pos + 1U < bc_len && bc[pos + 1U] == 8U) {
        pos += 2U;
    } else {
        return 0;
    }
    /* special * (104) */
    if (pos >= bc_len || bc[pos] != 104U) return 0;
    pos += 1U;
    /* pushTemp 1 (65) for at:put: */
    if (nargs == 2U) {
        if (pos >= bc_len || bc[pos] != 65U) return 0;
        pos += 1U;
    }
    /* literal send 1-arg (144..159), 2-arg (160..175), or extSend (234) */
    if (pos >= bc_len) return 0;
    uint32_t sel_lit = 0xFFFFFFFFU;
    if (nargs == 1U && bc[pos] >= 144U && bc[pos] <= 159U) {
        sel_lit = (uint32_t)(bc[pos] - 144U);
        pos += 1U;
    } else if (nargs == 2U && bc[pos] >= 160U && bc[pos] <= 175U) {
        sel_lit = (uint32_t)(bc[pos] - 160U);
        pos += 1U;
    } else if (bc[pos] == 234U && pos + 1U < bc_len && (uint32_t)(bc[pos + 1U] & 7U) == nargs) {
        sel_lit = (uint32_t)(bc[pos + 1U] >> 3);
        pos += 2U;
    } else {
        return 0;
    }
    /* returnTop (92) at exact end of method bytecodes */
    if (pos + 1U != bc_len || bc[pos] != 92U) return 0;
    if (sel_lit >= nlits) return 0;
    Oop sel = *(Oop *)((char *)(uintptr_t)m + 16U + (size_t)sel_lit * 8U);
    if (nargs == 1U) {
        if (!llvmir_aot_sym_eq(sel, "at64Bits:", 9)) return 0;
        return llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel)) == 614U;
    }
    if (!llvmir_aot_sym_eq(sel, "at64Bits:put:", 13)) return 0;
    return llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel)) == 629U;
}

static uint32_t
llvmir_aot_verify_f64_class(Oop sel_at, Oop sel_atput, Oop sel_size)
{
    Oop clsObj = llvmir_aot_spl_at(SPUR_CLASS_FLOAT64ARRAY_SPL_IDX);
    uint32_t ci = llvmir_aot_verify_class_layout(clsObj, 9U, 9U);
    if (ci == 0xFFFFFFFFU) return 0xFFFFFFFFU;
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_size)) != 62U) return 0xFFFFFFFFU;
    if (!llvmir_aot_match_at64_template(ci, llvmir_aot_lookup_method_ro(ci, sel_at), 1U)) return 0xFFFFFFFFU;
    if (!llvmir_aot_match_at64_template(ci, llvmir_aot_lookup_method_ro(ci, sel_atput), 2U)) return 0xFFFFFFFFU;
    return ci;
}

/* Verify fixed-class special-selector methods once per g_aot_epoch (cleared on EVERY
 * flushCache/become/CompiledMethod>>at:put: so Reflectivity MetaLinks are 100% honored!). */
static void
llvmir_aot_refresh_fast_flags(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (g_aot_fast_flags_epoch == g_aot_epoch) return;
    if (!GIV(specialObjectsOop) || !GIV(nilObj)) return;
    Oop spls = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + SpecialSelectors * 8U));
    if (spls == 0 || !OOP_IS_PTR(spls)) return;
    llvmir_aot_clear_fast_flags();
    g_aot_fast_flags_epoch = g_aot_epoch;

    Oop sel_at    = *(Oop *)((char *)(uintptr_t)spls + 8U + 16U * 16U);
    Oop sel_atput = *(Oop *)((char *)(uintptr_t)spls + 8U + 17U * 16U);
    Oop sel_size  = *(Oop *)((char *)(uintptr_t)spls + 8U + 18U * 16U);
    Oop sel_v0    = *(Oop *)((char *)(uintptr_t)spls + 8U + 25U * 16U);
    Oop sel_v1    = *(Oop *)((char *)(uintptr_t)spls + 8U + 26U * 16U);
    Oop sel_do    = *(Oop *)((char *)(uintptr_t)spls + 8U + 27U * 16U);

    g_aot_arr_ci  = llvmir_aot_verify_spl_class(ClassArray,      2U,  2U,  sel_at, 60U, sel_atput, 61U, sel_size, 62U);
    g_aot_barr_ci = llvmir_aot_verify_spl_class(ClassByteArray,  16U, 23U, sel_at, 60U, sel_atput, 61U, sel_size, 62U);
    g_aot_bstr_ci = llvmir_aot_verify_spl_class(ClassByteString, 16U, 23U, sel_at, 63U, sel_atput, 64U, sel_size, 62U);
    g_aot_f32_ci  = llvmir_aot_verify_f32_class(sel_at, sel_atput, sel_size);
    g_aot_f64_ci  = llvmir_aot_verify_f64_class(sel_at, sel_atput, sel_size);

    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_CLASS_FULL_CLOSURE_IDX, sel_v0)) == 207U) {
        g_aot_fast_flags |= 1U;
    }
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_CLASS_FULL_CLOSURE_IDX, sel_v1)) == 207U) {
        g_aot_fast_flags |= 2U;
    }
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_CLASS_ARRAY_IDX, sel_at)) == 60U) {
        g_aot_arr_ops_mask |= 1U;
    }
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_CLASS_ARRAY_IDX, sel_atput)) == 61U) {
        g_aot_arr_ops_mask |= 2U;
    }
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_CLASS_ARRAY_IDX, sel_size)) == 62U) {
        g_aot_arr_ops_mask |= 4U;
    }
    if ((g_aot_arr_ops_mask & 7U) == 7U) {
        g_aot_fast_flags |= 64U;
    }
    Oop m_do = llvmir_aot_lookup_method_ro(SPUR_CLASS_ARRAY_IDX, sel_do);
    if (llvmir_aot_method_prim_idx(m_do) == 0U) {
        uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m_do + 8);
        uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
        uint32_t mfmt = (uint32_t)(((*(uint32_t *)(uintptr_t)m_do) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
        uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m_do + 7);
        if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m_do - 8)) & 0x00FFFFFFFFFFFFFFULL;
        uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
        if (mbytes == (uint64_t)bcs + 27ULL + 5ULL) {
            static const uint8_t exp_do[27] = {
                76, 114, 209, 81, 245, 2, 66, 65, 100, 239, 14,
                64, 76, 66, 112, 122, 216, 66, 81, 96, 210, 225, 255, 237, 237, 216, 88
            };
            if (memcmp((const uint8_t *)(uintptr_t)m_do + bcs, exp_do, 27) == 0) {
                g_aot_fast_flags |= 8U;
            }
        }
    }
    /* Re-populate non-special-selector flags in O(1) using the 4 cached methodCache slots
     * (only falling back to a single methodCache scan if a probe collision evicted one of them!). */
    uint32_t slots[4] = { g_aot_mc_slot_vv, g_aot_mc_slot_ado, g_aot_mc_slot_akey, g_aot_mc_slot_ispt };
    static const uint32_t slot_bits[4] = { 4U, 16U, 32U, 256U };
    int need_rescan = 0;
    for (int k = 0; k < 4; k++) {
        uint32_t idx = slots[k];
        if (idx < (uint32_t)MethodCacheSize) {
            sqIntptr_t *e = &GIV(methodCache)[idx];
            if (e[MethodCacheSelector] != 0) {
                llvmir_aot_record_fast_class(e, (usqInt)e[MethodCacheMethod]);
            }
            if ((g_aot_fast_flags & slot_bits[k]) == 0U) {
                need_rescan = 1;
            }
        }
    }
    if (need_rescan) {
        for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
            sqIntptr_t *e = &GIV(methodCache)[i];
            if (e[MethodCacheSelector] == 0) continue;
            sqIntptr_t pf = e[MethodCachePrimFunction];
            if (pf == 264 || pf == 257 || pf == 0 || pf == (sqIntptr_t)primitiveFullClosureValue) {
                llvmir_aot_record_fast_class(e, (usqInt)e[MethodCacheMethod]);
            }
        }
        /* Clear any cached slot whose entry was genuinely flushed/evicted so subsequent
         * OpalCompiler flushes stay O(1) instead of rescanning methodCache! */
        if ((g_aot_fast_flags & 4U) == 0U)   g_aot_mc_slot_vv   = 0xFFFFFFFFU;
        if ((g_aot_fast_flags & 16U) == 0U)  g_aot_mc_slot_ado  = 0xFFFFFFFFU;
        if ((g_aot_fast_flags & 32U) == 0U)  g_aot_mc_slot_akey = 0xFFFFFFFFU;
        if ((g_aot_fast_flags & 256U) == 0U) g_aot_mc_slot_ispt = 0xFFFFFFFFU;
    }
    llvmir_ensure_clean_closure_ci(NULL);
    if (g_clean_closure_ci != 0U && g_clean_closure_v2_ok) {
        g_aot_fast_flags |= 128U;
    }
    g_hot_state_gen++;
}

static inline void
llvmir_aot_ensure_fast_flags(void)
{
    if (__builtin_expect(g_aot_fast_flags_epoch != g_aot_epoch, 0)) {
        llvmir_aot_refresh_fast_flags();
    }
}

/* Lazy Reflectivity-safe WordArray classIndex adoption (WordArray is not in specialObjectsArray).
 * Strictly read-only on Spur heap; caches rejected class indices per epoch to avoid thrashing. */
LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE uint32_t
llvmir_aot_try_adopt_word_ci(LLVMIRHotState *st, uint32_t ci)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    llvmir_aot_ensure_fast_flags();
    if (g_aot_word_ci != 0xFFFFFFFFU) {
        if (st) st->aotWordArrayClassIdx = g_aot_word_ci;
        return g_aot_word_ci;
    }
    if (ci == 0U || ci == SPUR_FWD_PUN || ci >= 0x400000U) return 0xFFFFFFFFU;
    for (uint32_t i = 0; i < g_aot_word_rej_cnt; i++) {
        if (g_aot_word_rej[i] == ci) return 0xFFFFFFFFU;
    }
    if (!GIV(specialObjectsOop) || !GIV(nilObj)) return 0xFFFFFFFFU;
    Oop spls = llvmir_aot_spl_at(SpecialSelectors);
    if (spls == 0 || !OOP_IS_PTR(spls)) return 0xFFFFFFFFU;
    Oop clsObj = (Oop)classOrNilAtIndex((sqInt)ci);
    if (clsObj != 0 && OOP_IS_PTR(clsObj)
        && llvmir_aot_verify_class_layout(clsObj, 10U, 11U) == ci
        && llvmir_aot_class_name_eq(clsObj, "WordArray", 9)) {
        Oop sel_at    = *(Oop *)((char *)(uintptr_t)spls + 8U + 16U * 16U);
        Oop sel_atput = *(Oop *)((char *)(uintptr_t)spls + 8U + 17U * 16U);
        Oop sel_size  = *(Oop *)((char *)(uintptr_t)spls + 8U + 18U * 16U);
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_at)) == 60U
            && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_atput)) == 61U
            && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, sel_size)) == 62U) {
            /* If basicAt:/basicAt:put: were already verified before WordArray adoption,
             * verify WordArray also resolves them to prim 60/61 (else clear bit to re-verify). */
            if ((g_aot_sel_flags & (1U << LLVMIR_KSEL_BASIC_AT)) != 0U) {
                Oop ksel = (Oop)llvmir_aot_ksel[LLVMIR_KSEL_BASIC_AT];
                if (ksel == 0 || llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, ksel)) != 60U) {
                    g_aot_sel_flags &= ~(1U << LLVMIR_KSEL_BASIC_AT);
                    llvmir_aot_ksel[LLVMIR_KSEL_BASIC_AT] = 0ULL;
                }
            }
            if ((g_aot_sel_flags & (1U << LLVMIR_KSEL_BASIC_AT_PUT)) != 0U) {
                Oop ksel = (Oop)llvmir_aot_ksel[LLVMIR_KSEL_BASIC_AT_PUT];
                if (ksel == 0 || llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(ci, ksel)) != 61U) {
                    g_aot_sel_flags &= ~(1U << LLVMIR_KSEL_BASIC_AT_PUT);
                    llvmir_aot_ksel[LLVMIR_KSEL_BASIC_AT_PUT] = 0ULL;
                }
            }
            g_aot_word_ci = ci;
            if (st) {
                st->aotWordArrayClassIdx = ci;
                st->aotSelFlags = g_aot_sel_flags;
            }
            g_hot_state_gen++;
            return ci;
        }
    }
    if (g_aot_word_rej_cnt < LLVMIR_WORD_REJ_MAX) {
        g_aot_word_rej[g_aot_word_rej_cnt++] = ci;
    }
    return 0xFFFFFFFFU;
}

/* Reflectivity-safe check that a method literal selector is #bitXor: and SmallInteger>>#bitXor:
 * resolves to stock primitive 16 (called once in strip-mined vector preheader, zero GC/mutation). */
LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE int32_t
llvmir_aot_is_bitxor_sel(LLVMIRHotState *st, Oop sel)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    (void)st;
    llvmir_aot_ensure_fast_flags();
    if (sel == 0 || !OOP_IS_PTR(sel)) return 0;
    if (g_aot_bitxor_sel == sel && g_aot_bitxor_fgc == GIV(statFullGCs)) return 1;
    if (!llvmir_aot_sym_eq(sel, "bitXor:", 7)) return 0;
    Oop smi_cls = llvmir_aot_spl_at(ClassSmallInteger);
    if (smi_cls == 0 || !OOP_IS_PTR(smi_cls) || (Oop)classOrNilAtIndex(SPUR_SMI_TAG) != smi_cls) return 0;
    if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel)) != 16U) return 0;
    if ((usqInt)sel < GIV(memoryMap)->newSpaceStart || (usqInt)sel >= GIV(memoryMap)->newSpaceEnd) {
        g_aot_bitxor_sel = sel;
        g_aot_bitxor_fgc = GIV(statFullGCs);
    }
    return 1;
}

static inline int
llvmir_aot_smi_cls_ok(void)
{
    Oop smi_cls = llvmir_aot_spl_at(ClassSmallInteger);
    return smi_cls != 0 && OOP_IS_PTR(smi_cls) && (Oop)classOrNilAtIndex(SPUR_SMI_TAG) == smi_cls;
}

static inline int
llvmir_aot_sfloat_cls_ok(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop sf_cls = (Oop)classOrNilAtIndex(SPUR_SFLOAT_TAG);
    return sf_cls != 0 && OOP_IS_PTR(sf_cls) && sf_cls != (Oop)GIV(nilObj);
}

static int
llvmir_aot_match_exact_bc(Oop m, uint32_t exp_nargs, const uint8_t *exp_bc, uint32_t exp_len)
{
    if (llvmir_aot_method_prim_idx(m) != 0U) return 0;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8U);
    uint32_t nargs = (uint32_t)((hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    if (nargs != exp_nargs) return 0;
    uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    uint32_t mfmt = (uint32_t)(((*(uint32_t *)(uintptr_t)m) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
    uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
    if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
    uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
    /* Standard Pharo source-pointer CompiledMethod trailer is 5 bytes.
     * Note: a non-5-byte trailer (e.g. embedded source / no trailer) safely fails
     * this equality check and falls back to the canonical slow send path. */
    if (mbytes != (uint64_t)bcs + (uint64_t)exp_len + 5ULL) return 0;
    return memcmp((const uint8_t *)(uintptr_t)m + bcs, exp_bc, exp_len) == 0;
}

/* Reflectivity-safe cold verifier for Pass 3 AOT known-selector fast sends (M7).
 * Strictly read-only on Spur heap; validates exact Symbol bytes, Oop identity in
 * MethodDictionary, tenured CompiledMethod primitives/bytecodes, and class layouts. */
LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE int32_t
llvmir_aot_verify_ksel(LLVMIRHotState *st, Oop sel, uint32_t kind)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (kind >= LLVMIR_KSEL_COUNT || sel == 0 || !OOP_IS_PTR(sel)) return 0;
    if ((*(uint32_t *)(uintptr_t)sel & 0x3FFFF7U) == 0U) return 0;
    llvmir_aot_ensure_fast_flags();
    if (!GIV(specialObjectsOop) || !GIV(nilObj)) return 0;

    switch (kind) {
    case LLVMIR_KSEL_BYTE_AT:
        if (!llvmir_aot_sym_eq(sel, "byteAt:", 7)) return 0;
        if (g_aot_bstr_ci == 0xFFFFFFFFU || g_aot_barr_ci == 0xFFFFFFFFU) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_bstr_ci, sel)) != 60U) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_barr_ci, sel)) != 60U) return 0;
        break;
    case LLVMIR_KSEL_BASIC_AT:
        if (!llvmir_aot_sym_eq(sel, "basicAt:", 8)) return 0;
        if (g_aot_arr_ci == 0xFFFFFFFFU || g_aot_bstr_ci == 0xFFFFFFFFU || g_aot_barr_ci == 0xFFFFFFFFU) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_arr_ci, sel)) != 60U) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_bstr_ci, sel)) != 60U) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_barr_ci, sel)) != 60U) return 0;
        if (g_aot_word_ci != 0xFFFFFFFFU
            && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_word_ci, sel)) != 60U) {
            return 0;
        }
        break;
    case LLVMIR_KSEL_BASIC_AT_PUT:
        if (!llvmir_aot_sym_eq(sel, "basicAt:put:", 12)) return 0;
        if (g_aot_arr_ci == 0xFFFFFFFFU || g_aot_bstr_ci == 0xFFFFFFFFU || g_aot_barr_ci == 0xFFFFFFFFU) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_arr_ci, sel)) != 61U) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_bstr_ci, sel)) != 61U) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_barr_ci, sel)) != 61U) return 0;
        if (g_aot_word_ci != 0xFFFFFFFFU
            && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_word_ci, sel)) != 61U) {
            return 0;
        }
        break;
    case LLVMIR_KSEL_BYTE_AT_PUT:
        if (!llvmir_aot_sym_eq(sel, "byteAt:put:", 11)) return 0;
        if (g_aot_bstr_ci == 0xFFFFFFFFU || g_aot_barr_ci == 0xFFFFFFFFU) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_bstr_ci, sel)) != 61U) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_aot_barr_ci, sel)) != 61U) return 0;
        break;
    case LLVMIR_KSEL_BIT_XOR:
        if (!llvmir_aot_sym_eq(sel, "bitXor:", 7)) return 0;
        if (!llvmir_aot_smi_cls_ok()) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel)) != 16U) return 0;
        break;
    case LLVMIR_KSEL_MIN: {
        static const uint8_t exp_min[8] = { 76, 64, 98, 193, 76, 176, 64, 92 };
        if (!llvmir_aot_sym_eq(sel, "min:", 4)) return 0;
        if (!llvmir_aot_smi_cls_ok() || !llvmir_aot_sfloat_cls_ok()) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel), 1U, exp_min, 8U)) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SFLOAT_TAG, sel), 1U, exp_min, 8U)) return 0;
        break;
    }
    case LLVMIR_KSEL_MAX: {
        static const uint8_t exp_max[8] = { 76, 64, 99, 193, 76, 176, 64, 92 };
        if (!llvmir_aot_sym_eq(sel, "max:", 4)) return 0;
        if (!llvmir_aot_smi_cls_ok() || !llvmir_aot_sfloat_cls_ok()) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel), 1U, exp_max, 8U)) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SFLOAT_TAG, sel), 1U, exp_max, 8U)) return 0;
        break;
    }
    case LLVMIR_KSEL_BETWEEN_AND: {
        static const uint8_t exp_between[10] = { 76, 64, 101, 195, 76, 65, 100, 176, 78, 92 };
        if (!llvmir_aot_sym_eq(sel, "between:and:", 12)) return 0;
        if (!llvmir_aot_smi_cls_ok()) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel), 2U, exp_between, 10U)) return 0;
        break;
    }
    case LLVMIR_KSEL_SQRT:
        if (!llvmir_aot_sym_eq(sel, "sqrt", 4)) return 0;
        if (!llvmir_aot_sfloat_cls_ok()) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_SFLOAT_TAG, sel)) != 555U) return 0;
        break;
    case LLVMIR_KSEL_SQUARED: {
        static const uint8_t exp_sq[4] = { 76, 76, 104, 92 };
        if (!llvmir_aot_sym_eq(sel, "squared", 7)) return 0;
        if (!llvmir_aot_smi_cls_ok() || !llvmir_aot_sfloat_cls_ok()) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel), 0U, exp_sq, 4U)) return 0;
        if (!llvmir_aot_match_exact_bc(llvmir_aot_lookup_method_ro(SPUR_SFLOAT_TAG, sel), 0U, exp_sq, 4U)) return 0;
        break;
    }
    case LLVMIR_KSEL_AS_FLOAT:
        if (!llvmir_aot_sym_eq(sel, "asFloat", 7)) return 0;
        if (!llvmir_aot_smi_cls_ok()) return 0;
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(SPUR_SMI_TAG, sel)) != 40U) return 0;
        break;
    default:
        return 0;
    }

    g_aot_sel_flags |= (1U << kind);
    if ((usqInt)sel < GIV(memoryMap)->newSpaceStart || (usqInt)sel >= GIV(memoryMap)->newSpaceEnd) {
        llvmir_aot_ksel[kind] = (uint64_t)sel;
    }
    if (st) {
        st->aotSelFlags = g_aot_sel_flags;
    }
    g_hot_state_gen++;
    return 1;
}

/* Reflectivity-safe AOT fast-path verifier (populated ONLY from verified OldSpace/PermSpace
 * methodCache entries, cleared on EVERY g_aot_epoch invalidation!). */
static void
llvmir_aot_record_fast_class_body(sqIntptr_t *e, usqInt m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!GIV(specialObjectsOop)) return;
    if (OOP_IS_PTR((Oop)m)
        && m >= GIV(memoryMap)->newSpaceStart
        && m < GIV(memoryMap)->newSpaceEnd) {
        return;
    }
    Oop spls = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + SpecialSelectors * 8U));
    if (spls == 0 || !OOP_IS_PTR(spls)) return;
    Oop sel = (Oop)e[MethodCacheSelector];
    uint32_t cls = (uint32_t)e[MethodCacheClass];
    sqIntptr_t pf = e[MethodCachePrimFunction];
    uint32_t *w = (uint32_t *)e;

    if (cls == SPUR_CLASS_FULL_CLOSURE_IDX && pf == (sqIntptr_t)primitiveFullClosureValue) {
        uint32_t na = (w[12] >> 8) & 255U;
        Oop sel_v0 = *(Oop *)((char *)(uintptr_t)spls + 8U + 25U * 16U);
        Oop sel_v1 = *(Oop *)((char *)(uintptr_t)spls + 8U + 26U * 16U);
        if (na == 0U && sel == sel_v0) g_aot_fast_flags |= 1U;
        else if (na == 1U && sel == sel_v1) g_aot_fast_flags |= 2U;
        else if (na == 2U && llvmir_aot_sym_eq(sel, "value:value:", 12)) {
            g_aot_fast_flags |= 4U;
            g_aot_mc_slot_vv = (uint32_t)(e - GIV(methodCache));
            if (g_clean_closure_ci != 0U && !g_clean_closure_v2_ok
                && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(g_clean_closure_ci, sel)) == 207U) {
                g_clean_closure_v2_ok = 1U;
                g_aot_fast_flags |= 128U;
            }
        }
        return;
    }
    if (cls == SPUR_CLASS_ARRAY_IDX) {
        Oop sel_do    = *(Oop *)((char *)(uintptr_t)spls + 8U + 27U * 16U);
        Oop sel_at    = *(Oop *)((char *)(uintptr_t)spls + 8U + 16U * 16U);
        Oop sel_atput = *(Oop *)((char *)(uintptr_t)spls + 8U + 17U * 16U);
        Oop sel_size  = *(Oop *)((char *)(uintptr_t)spls + 8U + 18U * 16U);
        if (sel == sel_at && pf == (sqIntptr_t)primitiveAt) {
            g_aot_arr_ops_mask |= 1U;
            if ((g_aot_arr_ops_mask & 7U) == 7U) g_aot_fast_flags |= 64U;
            return;
        }
        if (sel == sel_atput && pf == (sqIntptr_t)primitiveAtPut) {
            g_aot_arr_ops_mask |= 2U;
            if ((g_aot_arr_ops_mask & 7U) == 7U) g_aot_fast_flags |= 64U;
            return;
        }
        if (sel == sel_size && pf == (sqIntptr_t)primitiveSize) {
            g_aot_arr_ops_mask |= 4U;
            if ((g_aot_arr_ops_mask & 7U) == 7U) g_aot_fast_flags |= 64U;
            return;
        }
        if (pf == 0 && w[11] < 254U && sel == sel_do && OOP_IS_PTR((Oop)m)) {
            /* Verify exact SequenceableCollection>>do: loop bytecodes! */
            uint32_t bcs = w[10];
            uint32_t mfmt = (uint32_t)(((usqInt)longAt(m) >> 24) & 31U);
            uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
            if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
            uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
            if (mbytes == (uint64_t)bcs + 27ULL + 5ULL) {
                static const uint8_t exp_do[27] = {
                    76, 114, 209, 81, 245, 2, 66, 65, 100, 239, 14,
                    64, 76, 66, 112, 122, 216, 66, 81, 96, 210, 225, 255, 237, 237, 216, 88
                };
                if (memcmp((const uint8_t *)(uintptr_t)m + bcs, exp_do, 27) == 0) {
                    g_aot_fast_flags |= 8U;
                }
            }
        }
        return;
    }
    if (pf == 257 && llvmir_aot_sym_eq(sel, "isPoint", 7)) {
        uint64_t phdr = llvmir_compute_point_header();
        uint32_t pt_ci = (uint32_t)phdr & SPUR_CLASS_INDEX_MASK;
        if (phdr != 0ULL && cls == pt_ci) {
            Oop sel_x = *(Oop *)((char *)(uintptr_t)spls + 8U + 30U * 16U);
            Oop sel_y = *(Oop *)((char *)(uintptr_t)spls + 8U + 31U * 16U);
            if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(pt_ci, sel_x)) == 264U
                && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(pt_ci, sel_y)) == 265U) {
                g_aot_fast_flags |= 256U;
                g_aot_mc_slot_ispt = (uint32_t)(e - GIV(methodCache));
            }
        }
        return;
    }
    if (pf == 264 && llvmir_aot_sym_eq(sel, "key", 3)) {
        Oop sel_v0 = *(Oop *)((char *)(uintptr_t)spls + 8U + 25U * 16U);
        if (llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(cls, sel_v0)) == 265U) {
            /* Walk up superclass chain to find exact `Association` (rejects sibling
             * `LiteralVariable`, and works even when `GlobalVariable`/`ClassVariable` hits first!). */
            Oop nil_v = (Oop)GIV(nilObj);
            Oop cur = (Oop)classOrNilAtIndex((sqInt)cls);
            for (int depth = 0; depth < 8 && OOP_IS_PTR(cur) && cur != nil_v; depth++) {
                if (llvmir_aot_class_name_eq(cur, "Association", 11)) {
                    uint32_t aci = (uint32_t)(((*(uint64_t *)(uintptr_t)cur) >> 32) & 0x3FFFFFULL);
                    if (aci != 0U
                        && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(aci, sel)) == 264U
                        && llvmir_aot_method_prim_idx(llvmir_aot_lookup_method_ro(aci, sel_v0)) == 265U) {
                        g_aot_assoc_ci = aci;
                        g_aot_assoc_kv_mask = 3U;
                        g_aot_fast_flags |= 32U;
                        g_aot_mc_slot_akey = (uint32_t)(e - GIV(methodCache));
                    }
                    break;
                }
                cur = *(Oop *)((char *)(uintptr_t)cur + 8U + SuperclassIndex * 8U);
            }
        }
        return;
    }
    if (pf == 0 && w[11] < 254U && llvmir_aot_sym_eq(sel, "associationsDo:", 15) && OOP_IS_PTR((Oop)m)) {
        Oop cls_obj = (Oop)classOrNilAtIndex((sqInt)cls);
        if (llvmir_aot_class_name_eq(cls_obj, "Dictionary", 10)) {
            uint32_t bcs = w[10];
            uint32_t mfmt = (uint32_t)(((usqInt)longAt(m) >> 24) & 31U);
            uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
            if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
            uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
            if (mbytes == (uint64_t)bcs + 15ULL + 5ULL) {
                static const uint8_t exp_ado[15] = {
                    0, 80, 102, 192, 88, 79, 216, 1, 64, 249, 0, 1, 123, 216, 88
                };
                static const uint8_t exp_ado_cb[10] = {
                    64, 83, 79, 118, 187, 216, 65, 64, 122, 94
                };
                if (memcmp((const uint8_t *)(uintptr_t)m + bcs, exp_ado, 15) == 0) {
                    /* Also verify literal 0 (the inner CompiledBlock pushed by `249 0 1`)
                     * so redefining associationsDo: with a modified inner block or block-level
                     * Reflectivity MetaLink never triggers the inlined fast loop! */
                    uint64_t m_hd = *(uint64_t *)((char *)(uintptr_t)m + 8U);
                    uint32_t m_nlits = (uint32_t)((m_hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
                    if (m_nlits >= 1U) {
                        Oop cb = *(Oop *)((char *)(uintptr_t)m + 16U);
                        while (OOP_IS_PTR(cb)
                               && ((*(uint32_t *)(uintptr_t)cb) & SPUR_CLASS_INDEX_MASK) == SPUR_FWD_PUN) {
                            cb = *(Oop *)((char *)(uintptr_t)cb + 8U);
                        }
                        if (OOP_IS_PTR(cb)) {
                            uint32_t cfmt = (uint32_t)(((*(uint32_t *)(uintptr_t)cb) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
                            if (cfmt >= SPUR_FMT_FIRST_METHOD) {
                                uint64_t chd = *(uint64_t *)((char *)(uintptr_t)cb + 8U);
                                uint32_t cnlits = (uint32_t)((chd >> 3) & SPUR_METHOD_NUMLITS_MASK);
                                uint32_t cnargs = (uint32_t)((chd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
                                uint32_t cntemps = (uint32_t)((chd >> SPUR_METHOD_TEMP_SHIFT) & 63ULL);
                                uint32_t cbcs = (uint32_t)(chd & 0x3FFF8ULL) + 16U;
                                uint64_t cns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)cb + 7);
                                if (cns == 255ULL) cns = (*(uint64_t *)((char *)(uintptr_t)cb - 8)) & 0x00FFFFFFFFFFFFFFULL;
                                uint64_t cbytes = 8ULL + cns * 8ULL - (uint64_t)(cfmt & 7U);
                                /* CompiledBlock: signFlag=1 (SistaV1), hasPrim=0, 1 arg, 2 temps, 2 lits, 10 exact bytecodes */
                                if ((chd >> 63) == 1ULL
                                    && (chd & SPUR_METHOD_HAS_PRIM_FLAG) == 0ULL
                                    && cnlits == 2U && cnargs == 1U && cntemps == 2U
                                    && cbytes == (uint64_t)cbcs + 10ULL
                                    && memcmp((const uint8_t *)(uintptr_t)cb + cbcs, exp_ado_cb, 10) == 0) {
                                    g_aot_dict_ci = cls;
                                    g_aot_fast_flags = (g_aot_fast_flags & 0x3FFU) | 16U | (cls << 10);
                                    g_aot_mc_slot_ado = (uint32_t)(e - GIV(methodCache));
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

static void
llvmir_aot_record_fast_class(sqIntptr_t *e, usqInt m)
{
    uint32_t old_ff = g_aot_fast_flags;
    uint32_t old_ac = g_aot_assoc_ci;
    llvmir_aot_record_fast_class_body(e, m);
    if (g_aot_fast_flags != old_ff || g_aot_assoc_ci != old_ac) {
        g_hot_state_gen++;
    }
}
#endif

/* =========================================================================
 * MethodCache activation metadata filler (called by addNewMethodToCache,
 * postBecome/followForwardedMethodsInMethodCache, and primitiveObjectAtPut)
 * ========================================================================= */
static void
llvmirFillMethodCacheEntry(sqIntptr_t *e, sqInt m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t *w = (uint32_t *)e;
    uint32_t nn = 255, na = 0, nt;
    usqInt hd = 0;
#ifdef LLVM_IR_AOT
    llvmir_aot_observe_eden_if_in_eden((Oop)m);
#endif
    if (((m & 7) == 0) && ((((usqInt)longAt(m)) >> 24) & 31) >= 24) {
        hd = (usqInt)longAt(m + 8);
        na = (uint32_t)((hd >> 27) & 15);
        nt = (uint32_t)((hd >> 21) & 63);
        if (!(hd & AlternateHeaderHasPrimFlag)) {
            nn = nt > na ? nt - na : 0;
        }
#ifdef LLVM_IR_JIT
        else if (e[MethodCachePrimFunction] == 0 && (hd >> 63) != 0ULL) {
            /* Marker primitives 198 (ensure:/ifCurtailed:) and 199 (on:do:) have pf==NULL
             * and execute straight through after skipping the 3-byte callPrimitive marker! */
            uint32_t mfmt = (uint32_t)((((usqInt)longAt(m)) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
            uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
            if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
            uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
            uint32_t bcs0 = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
            if (mbytes >= (uint64_t)bcs0 + 3ULL) {
                const uint8_t *bc0 = (const uint8_t *)(uintptr_t)m + bcs0;
                if (bc0[0] == 248U) {
                    uint32_t pidx = (uint32_t)bc0[1] | ((uint32_t)bc0[2] << 8);
                    if (pidx == 198U || pidx == 199U) {
                        nn = nt > na ? nt - na : 0;
                    }
                }
            }
        }
#endif
    }
    /* First bytecode offset = (hd & 0x3FFF8) + 16 (pointing AT the first bytecode) */
    w[10] = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    w[11] = nn;
    w[12] = 1U + (na << 8);
#if defined(LLVM_IR_AOT) && defined(LLVM_IR_JIT)
    if (nn != 255U && e[MethodCachePrimFunction] == 0) {
        uint32_t jhints = llvmir_jit_method_hints((Oop)m);
        void *jcode = (jhints & LLVMIR_JIT_HINT_NEVER) ? NULL : llvmir_jit_lookup_code((Oop)m);
        if (jcode) {
            e[7] = (sqIntptr_t)jcode;
            w[13] = 0U;
        } else {
            int32_t aidx = llvmir_aot_lookup_index((Oop)m);
            LLVMIRAotSlot *as = (aidx >= 0) ? LLVMIR_AOT_SLOT((uint32_t)aidx) : NULL;
            if (as && (as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE) && as->e.jit_e0 != NULL) {
                assert((uint32_t)aidx < LLVMIR_AOT_MAX_SLOTS && "AOT index overflows 24-bit methodCache[+52] field");
                e[7] = (sqIntptr_t)as->e.jit_e0;
                if ((jhints & LLVMIR_JIT_HINT_NEVER) || as->state == LLVMIR_AOT_SLOT_LIVE) {
                    /* Keep Pass 3 AOT / live Tier-3 ORC active with cnt=0 (never downgrade Tier-3 ORC to Pass 2 JIT) */
                    w[13] = LLVMIR_AOT_W13_FLAG | ((uint32_t)aidx & LLVMIR_AOT_W13_IDX_MASK);
                    if (jhints & LLVMIR_JIT_HINT_NEVER) g_jit_stat_hint_never++;
                } else {
                    uint32_t aot_cnt = (jhints & LLVMIR_JIT_HINT_EAGER) ? 1U : LLVMIR_AOT_TIERUP_COUNT;
                    /* bit31=1, bits[24..30]=7-bit tier-up countdown, bits[0..23]=24-bit aidx */
                    w[13] = LLVMIR_AOT_W13_FLAG | (aot_cnt << LLVMIR_AOT_W13_CNT_SHIFT)
                          | ((uint32_t)aidx & LLVMIR_AOT_W13_IDX_MASK);
                }
            } else {
                e[7] = 0;
                if (jhints & LLVMIR_JIT_HINT_NEVER) {
                    ((int32_t *)w)[13] = -1;
                    g_jit_stat_hint_never++;
                } else if (jhints & LLVMIR_JIT_HINT_EAGER) {
                    w[13] = 1U;
                } else {
                    w[13] = (uint32_t)LLVMIR_JIT_THRESHOLD;
                }
            }
        }
    } else {
        e[7] = 0;
        w[13] = 0;
    }
    llvmir_jit_mark_seen((Oop)m);
    llvmir_aot_mark_seen((Oop)m);
    llvmir_jit_record_fast_class(e, (usqInt)m);
    llvmir_aot_record_fast_class(e, (usqInt)m);
#elif defined(LLVM_IR_AOT)
    if (nn != 255U && e[MethodCachePrimFunction] == 0) {
        int32_t aidx = llvmir_aot_lookup_index((Oop)m);
        LLVMIRAotSlot *as = (aidx >= 0) ? LLVMIR_AOT_SLOT((uint32_t)aidx) : NULL;
        if (as && (as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE) && as->e.aot_fn != NULL) {
            e[7] = (sqIntptr_t)as->e.aot_fn;
            /* AOT roots (loops, fast-loops, recursive, Point/Rectangle: flags & 7 != 0) get
             * w[13] = -4 (4 consecutive bailouts before demoting this Pass-1 entry to 0, while
             * keeping e[7] intact for AOT->AOT calls!). Short non-looping helpers get w[13] = 0
             * so Pass 1 executes them inline without boundary churn while AOT->AOT still uses e[7]. */
            ((int32_t *)w)[13] = (as->e.flags & 7U) ? -4 : 0;
        } else {
            e[7] = 0;
            w[13] = 0U;
        }
    } else {
        e[7] = 0;
        w[13] = 0U;
    }
    llvmir_aot_mark_seen((Oop)m);
    llvmir_aot_record_fast_class(e, (usqInt)m);
#elif defined(LLVM_IR_JIT)
    if (nn != 255U && e[MethodCachePrimFunction] == 0) {
        uint32_t jhints = llvmir_jit_method_hints((Oop)m);
        void *jcode = (jhints & LLVMIR_JIT_HINT_NEVER) ? NULL : llvmir_jit_lookup_code((Oop)m);
        e[7] = (sqIntptr_t)jcode;
        if (jcode) {
            w[13] = 0U;
        } else if (jhints & LLVMIR_JIT_HINT_NEVER) {
            ((int32_t *)w)[13] = -1;
            g_jit_stat_hint_never++;
        } else if (jhints & LLVMIR_JIT_HINT_EAGER) {
            w[13] = 1U;
        } else {
            w[13] = (uint32_t)LLVMIR_JIT_THRESHOLD;
        }
    } else {
        e[7] = 0;
        w[13] = 0;
    }
    /* Reflectivity-safe fast-class verification: populated ONLY when methodCache
     * confirms the standard primitive or exact bytecode; cleared on every flush/become! */
    llvmir_jit_mark_seen((Oop)m);
    llvmir_jit_record_fast_class(e, (usqInt)m);
#endif
    llvmir_clean_closure_on_mc_fill(e, (usqInt)m);
}

static __attribute__((noinline)) void
llvmirRefillMethodCache(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    llvmir_clean_closure_invalidate(1);
    sqInt i;
    for (i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheSelector] && GIV(methodCache)[i + MethodCacheMethod]) {
            sqInt m = GIV(methodCache)[i + MethodCacheMethod];
            void (*pf)(void) = primitiveInvokeObjectAsMethod;
            if (((m & 7) == 0) && ((((usqInt)longAt(m)) >> 24) & 31) >= 24) {
                usqInt hd = (usqInt)longAt(m + 8);
                sqInt pidx = 0;
                if (hd & AlternateHeaderHasPrimFlag) {
                    uint32_t mfmt = (uint32_t)((((usqInt)longAt(m)) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK);
                    uint64_t mns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
                    if (mns == 255ULL) mns = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
                    uint64_t mbytes = 8ULL + mns * 8ULL - (uint64_t)(mfmt & 7U);
                    uint32_t bcs0 = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
                    if (mbytes >= (uint64_t)bcs0 + 3ULL) {
                        const uint8_t *bc0 = (const uint8_t *)(uintptr_t)m + bcs0;
                        pidx = (sqInt)((uint32_t)bc0[1] | ((uint32_t)bc0[2] << 8));
                    }
                }
                pf = (pidx > MaxPrimitiveIndex) ? 0 : primitiveTable[pidx];
            }
            GIV(methodCache)[i + MethodCachePrimFunction] = (sqIntptr_t)pf;
            llvmirFillMethodCacheEntry(&GIV(methodCache)[i], m);
        }
    }
}

/* =========================================================================
 * Sync LLVMIRHotState from StackInterpreter globals
 * ========================================================================= */
static inline void
llvmir_fill_hot_state_full(LLVMIRHotState *st)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    st->nilObj            = (Oop)GIV(nilObj);
    st->trueObj           = (Oop)GIV(trueObj);
    st->falseObj          = (Oop)GIV(falseObj);
    st->methodCache       = (void *)GIV(methodCache);
    st->atCache           = (void *)GIV(atCache);
    st->stackLimitPtr     = &GIV(stackLimit);
    st->hiddenRootsObj    = (Oop)GIV(hiddenRootsObj);
    st->specialSelectorsOop = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8 + SpecialSelectors * 8));
    st->freeStartPtr      = (uint64_t *)&GIV(freeStart);
    st->scavengeThreshPtr = (uint64_t *)&GIV(scavengeThreshold);
    st->argumentCountPtr  = (int64_t *)&GIV(argumentCount);
    st->spaceMaskToUse    = GIV(memoryMap)->spaceMaskToUse;
    st->oldSpaceMask      = GIV(memoryMap)->oldSpaceMask;
    st->newSpaceMask      = GIV(memoryMap)->newSpaceMask;
    st->newSpaceStart     = GIV(memoryMap)->newSpaceStart;
    /* Perm space is allocated lazily at fixed SPUR_PERM_SPACE_START; never replace with
     * UINT64_MAX when permSpaceStart==0 or lazy perm allocation would miss write barriers. */
    assert(GIV(memoryMap)->permSpaceStart == 0
           || GIV(memoryMap)->permSpaceStart == SPUR_PERM_SPACE_START);
#ifdef __EMSCRIPTEN__
    /* Ties the --address32 inline write-barrier shortcut to memoryEmscripten.c. */
    assert(GIV(memoryMap)->permSpaceStart == 0);
#else
    /* Young-receiver write-barrier fast path assumes PermSpace never aliases newSpaceMask. */
    assert((SPUR_PERM_SPACE_START & st->spaceMaskToUse) != st->newSpaceMask);
#endif
    st->permSpaceStart    = SPUR_PERM_SPACE_START;
    st->primFullClosureValue = (int64_t)(intptr_t)primitiveFullClosureValue;
    st->primClass         = (int64_t)(intptr_t)primitiveClass;
    st->primIdentical     = (int64_t)(intptr_t)primitiveIdentical;
    st->primNew           = (int64_t)(intptr_t)primitiveNew;
    st->primAt            = (int64_t)(intptr_t)primitiveAt;
    st->primStringAt      = (int64_t)(intptr_t)primitiveStringAt;
    st->primAtPut         = (int64_t)(intptr_t)primitiveAtPut;
    st->primStringAtPut   = (int64_t)(intptr_t)primitiveStringAtPut;
    st->pointHeader       = llvmir_cached_point_header();
    st->primMakePoint     = (int64_t)(intptr_t)primitiveMakePoint;
    st->primSize          = (int64_t)(intptr_t)primitiveSize;
    st->primNewWithArg    = (int64_t)(intptr_t)primitiveNewWithArg;
    st->primIdHash        = (int64_t)(intptr_t)primitiveIdentityHash;
    st->primFullClosureValueNoCS = (int64_t)(intptr_t)primitiveFullClosureValueNoContextSwitch;
#ifdef LLVM_IR_AOT
    llvmir_aot_ensure_fast_flags();
    st->aotFastFlags      = g_aot_fast_flags;
    st->assocClassIdx     = g_aot_assoc_ci;
#else
    st->aotFastFlags      = 0U;
    st->assocClassIdx     = 0xFFFFFFFFU;
#endif
    llvmir_ensure_clean_closure_ci(st);
#ifdef LLVM_IR_JIT
    st->retMap                 = g_jit_ret_map;
    st->jitMethodTable         = g_jit_mtbl;
    st->blockCounters          = g_jit_blk_cnts;
    st->arrayAtClassIdx        = g_jit_fc_arr_at;
    st->byteStringAtClassIdx   = g_jit_fc_bstr_at;
    st->byteArrayAtClassIdx    = g_jit_fc_barr_at;
    st->arrayAtPutClassIdx     = g_jit_fc_arr_ap;
    st->byteStringAtPutClassIdx = g_jit_fc_bstr_ap;
    st->byteArrayAtPutClassIdx = g_jit_fc_barr_ap;
    st->int32AtMatch           = g_jit_fc_i32_at;
    st->int32AtPutMatch        = g_jit_fc_i32_ap;
    st->eqIdentClasses         = g_jit_eq_ident_cls;
    st->byteSymbolEqClassIdx   = g_jit_fc_bsym_eq;
    st->byteArraySizeClassIdx  = g_jit_fc_barr_sz;
    st->charEqIsIdent          = g_jit_fc_char_eq;
    st->jitMegaCache           = g_jit_mega_cache;
#endif
#ifdef LLVM_IR_AOT
    st->aotOutEntry            = NULL;
    st->aotEpochPtr            = &g_aot_epoch;
    st->aotOutPc               = 0U;
    st->aotPad                 = 0U;
    st->aotArrayClassIdx        = g_aot_arr_ci;
    st->aotByteArrayClassIdx    = g_aot_barr_ci;
    st->aotByteStringClassIdx   = g_aot_bstr_ci;
    st->aotClassPad             = 0U;
    st->aotFloat32ArrayClassIdx = g_aot_f32_ci;
    st->aotFloat64ArrayClassIdx = g_aot_f64_ci;
    st->aotWordArrayClassIdx    = g_aot_word_ci;
    st->aotSelFlags             = g_aot_sel_flags;
    st->primBitXor              = (int64_t)(intptr_t)primitiveBitXor;
    st->primAsFloat             = (int64_t)(intptr_t)primitiveAsFloat;
    st->primSmallFloatSqrt      = (int64_t)(intptr_t)primitiveSmallFloatSquareRoot;
    st->primIntegerAt           = (int64_t)(intptr_t)primitiveIntegerAt;
    st->primIntegerAtPut        = (int64_t)(intptr_t)primitiveIntegerAtPut;
    st->aotOutEpoch             = 0ULL;
#endif
}

static inline void
llvmir_sync_hot_state(LLVMIRHotState *st)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    llvmir_fill_hot_state_full(st);
    g_hot_state_synced_gen = g_hot_state_gen;
    g_hot_state_synced_fgc = GIV(statFullGCs);
    g_hot_state_synced_ptr = st;
}

static __attribute__((noinline)) void
llvmir_sync_hot_state_slow(LLVMIRHotState *st)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (g_hot_state_synced_ptr != st || g_hot_state_synced_fgc != GIV(statFullGCs)) {
        llvmir_fill_hot_state_full(st);
    } else {
        st->pointHeader = llvmir_cached_point_header();
#ifdef LLVM_IR_AOT
        llvmir_aot_ensure_fast_flags();
        st->aotFastFlags          = g_aot_fast_flags;
        st->assocClassIdx         = g_aot_assoc_ci;
        st->aotArrayClassIdx        = g_aot_arr_ci;
        st->aotByteArrayClassIdx    = g_aot_barr_ci;
        st->aotByteStringClassIdx   = g_aot_bstr_ci;
        st->aotFloat32ArrayClassIdx = g_aot_f32_ci;
        st->aotFloat64ArrayClassIdx = g_aot_f64_ci;
        st->aotWordArrayClassIdx    = g_aot_word_ci;
        st->aotSelFlags             = g_aot_sel_flags;
#endif
        llvmir_ensure_clean_closure_ci(st);
#ifdef LLVM_IR_JIT
        st->arrayAtClassIdx         = g_jit_fc_arr_at;
        st->byteStringAtClassIdx    = g_jit_fc_bstr_at;
        st->byteArrayAtClassIdx     = g_jit_fc_barr_at;
        st->arrayAtPutClassIdx      = g_jit_fc_arr_ap;
        st->byteStringAtPutClassIdx = g_jit_fc_bstr_ap;
        st->byteArrayAtPutClassIdx  = g_jit_fc_barr_ap;
        st->int32AtMatch            = g_jit_fc_i32_at;
        st->int32AtPutMatch         = g_jit_fc_i32_ap;
        st->byteSymbolEqClassIdx    = g_jit_fc_bsym_eq;
        st->byteArraySizeClassIdx   = g_jit_fc_barr_sz;
        st->charEqIsIdent           = g_jit_fc_char_eq;
#endif
    }
    g_hot_state_synced_gen = g_hot_state_gen;
    g_hot_state_synced_fgc = GIV(statFullGCs);
    g_hot_state_synced_ptr = st;
}

static inline void
llvmir_sync_hot_state_fast(LLVMIRHotState *st)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    st->specialSelectorsOop = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8 + SpecialSelectors * 8));
    if (__builtin_expect(g_hot_state_synced_gen != g_hot_state_gen
                         || g_hot_state_synced_fgc != GIV(statFullGCs)
                         || g_hot_state_synced_ptr != st, 0)) {
        llvmir_sync_hot_state_slow(st);
    }
#if defined(DEBUGVM) && DEBUGVM
    {
        /* Side-effect-free shadow check against VM globals (never calls refreshers or bumps gen!) */
        assert(st->nilObj == (Oop)GIV(nilObj));
        assert(st->trueObj == (Oop)GIV(trueObj));
        assert(st->falseObj == (Oop)GIV(falseObj));
        assert(st->hiddenRootsObj == (Oop)GIV(hiddenRootsObj));
        assert(st->specialSelectorsOop == (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8 + SpecialSelectors * 8)));
        assert(st->pointHeader == llvmir_compute_point_header());
#ifdef LLVM_IR_AOT
        if (g_aot_fast_flags_epoch == g_aot_epoch) {
            assert(st->aotFastFlags == g_aot_fast_flags);
            assert(st->assocClassIdx == g_aot_assoc_ci);
            assert(st->aotArrayClassIdx == g_aot_arr_ci);
            assert(st->aotByteArrayClassIdx == g_aot_barr_ci);
            assert(st->aotByteStringClassIdx == g_aot_bstr_ci);
            assert(st->aotFloat32ArrayClassIdx == g_aot_f32_ci);
            assert(st->aotFloat64ArrayClassIdx == g_aot_f64_ci);
            assert(st->aotWordArrayClassIdx == g_aot_word_ci);
            assert(st->aotSelFlags == g_aot_sel_flags);
        }
#else
        assert(st->aotFastFlags == 0U);
        assert(st->assocClassIdx == 0xFFFFFFFFU);
#endif
        if (g_clean_closure_ver_ep == g_clean_closure_epoch) {
            assert(st->cleanClosureClassIdx == g_clean_closure_ci);
        }
#ifdef LLVM_IR_JIT
        assert(st->arrayAtClassIdx == g_jit_fc_arr_at);
        assert(st->byteStringAtClassIdx == g_jit_fc_bstr_at);
        assert(st->byteArrayAtClassIdx == g_jit_fc_barr_at);
        assert(st->arrayAtPutClassIdx == g_jit_fc_arr_ap);
        assert(st->byteStringAtPutClassIdx == g_jit_fc_bstr_ap);
        assert(st->byteArrayAtPutClassIdx == g_jit_fc_barr_ap);
        assert(st->int32AtMatch == g_jit_fc_i32_at);
        assert(st->int32AtPutMatch == g_jit_fc_i32_ap);
        assert(st->byteSymbolEqClassIdx == g_jit_fc_bsym_eq);
        assert(st->byteArraySizeClassIdx == g_jit_fc_barr_sz);
        assert(st->charEqIsIdent == g_jit_fc_char_eq);
#endif
    }
#endif
}

static inline void
llvmir_write_out_state(LLVMIRHotState *st, int ip_delta)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    llvmir_sync_hot_state_fast(st);
    st->out_ip     = GIV(instructionPointer) + ip_delta;
    st->out_sp     = GIV(stackPointer);
    st->out_fp     = GIV(framePointer);
    st->out_method = (Oop)GIV(method);
#ifdef LLVM_IR_JIT
    st->jitOutEntry = NULL;
#endif
#ifdef LLVM_IR_AOT
    st->aotOutEntry = NULL;
    st->aotOutPc    = 0U;
    st->aotOutEpoch = 0ULL;
#endif
}

static __attribute__((noinline)) sqInt
llvmirAfterPrimitive(char *savedFP, char *savedSP)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(primFailCode)) {
        retryPrimitiveOnFailure();
    }
    if (checkAllocFiller && (freeStart()) < GIV(scavengeThreshold) && (unsignedLongAt(freeStart())) != (freeStart())) {
        GIV(primFailCode) = PrimErrWritePastObject;
    }
    if (!GIV(primFailCode) && GIV(framePointer) == savedFP && GIV(stackPointer) != savedSP) {
        failUnbalancedPrimitive();
        GIV(stackPointer) = savedSP - GIV(argumentCount) * 8;
    }
    if (GIV(nextProfileTick) > 0) {
        checkProfileTick(GIV(newMethod));
    }
    return !GIV(primFailCode);
}

/* =========================================================================
 * Cold C Runtime Helpers (called ONLY from cold ghccc thunks in interp_pass1.o)
 * NOTE: Parameters use `arg_` prefix so they NEVER shadow file-scope globals
 *       when SQ_USE_GLOBAL_STRUCT == 0 (where GIV(x) expands to bare `x`).
 * ========================================================================= */
void
llvmir_rt_generic(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
#ifdef LLVM_IR_JIT
    unsigned char op_before = (unsigned char)(*arg_ip);
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_generic_op[op_before]++;
    }
#endif
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    interpretGeneric(LLVMIR_HE_DISPATCH, 0);
#ifdef LLVM_IR_JIT
    if ((op_before == 112U || op_before == 113U || op_before == 114U) && GIV(framePointer) == arg_fp) {
        /* commonAt/commonAtPut/bytecodePrimSize just ran without switching frames; promote verified
         * Array/ByteString/ByteArray classIndex from methodCache into fast-class slots. */
        Oop ssel = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8 + SpecialSelectors * 8));
        uint32_t sidx = (op_before == 112U) ? 16U : ((op_before == 113U) ? 17U : 18U);
        Oop sel = *(Oop *)((char *)(uintptr_t)ssel + 8 + (size_t)sidx * 16U);
        if (op_before == 112U) {
            if (g_jit_fc_arr_at  == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_ARRAY_IDX);
            if (g_jit_fc_bstr_at == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_BYTESTRING_IDX);
            if (g_jit_fc_barr_at == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_BYTEARRAY_IDX);
        } else if (op_before == 113U) {
            if (g_jit_fc_arr_ap  == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_ARRAY_IDX);
            if (g_jit_fc_bstr_ap == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_BYTESTRING_IDX);
            if (g_jit_fc_barr_ap == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_BYTEARRAY_IDX);
        } else {
            if (g_jit_fc_barr_sz == 0xFFFFFFFFU) llvmir_jit_promote_mc(sel, SPUR_CLASS_BYTEARRAY_IDX);
        }
    }
#endif
    llvmir_write_out_state(st, 0);
#ifdef LLVM_IR_AOT
    llvmir_aot_check_first_call(st, arg_fp);
#endif
#ifdef LLVM_IR_JIT
    st->out_tos = 0;
#ifdef LLVM_IR_AOT
    if (!st->aotOutEntry)
#endif
    {
        llvmir_jit_try_osr(st, 0);
        if (!st->jitOutEntry && st->out_fp != arg_fp) {
            llvmir_jit_tick_generic_activation(st);
        }
    }
#endif
}

void
llvmir_rt_send_miss(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method,
                    Oop arg_selector, uint32_t arg_class_tag, uint32_t arg_nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
#ifdef LLVM_IR_JIT
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_send_miss++;
    }
#endif
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(messageSelector)    = (sqInt)arg_selector;
    GIV(argumentCount)      = (sqInt)arg_nargs;
    interpretGeneric(LLVMIR_HE_SEND, (sqInt)arg_class_tag);
    llvmir_write_out_state(st, 0);
#ifdef LLVM_IR_AOT
    llvmir_aot_check_first_call(st, arg_fp);
#endif
#ifdef LLVM_IR_JIT
    llvmir_jit_try_eager_on_send_miss(st, arg_fp);
#endif
}

void
llvmir_rt_exec_method(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method,
                      sqIntptr_t *arg_mc_entry, uint32_t arg_nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
#ifdef LLVM_IR_JIT
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_exec_method++;
    }
#endif
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(argumentCount)      = (sqInt)arg_nargs;
    GIV(messageSelector)    = (sqInt)arg_mc_entry[MethodCacheSelector];
    GIV(newMethod)          = (usqInt)arg_mc_entry[MethodCacheMethod];
    GIV(lastMethodCacheProbeWrite) = (sqInt)(arg_mc_entry - GIV(methodCache));
    primitiveFunctionPointer = (void (*)())arg_mc_entry[MethodCachePrimFunction];
    interpretGeneric(LLVMIR_HE_EXECUTE, 0);
    llvmir_write_out_state(st, 0);
}

void
llvmir_rt_call_prim(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method,
                    sqIntptr_t *arg_mc_entry, uint32_t arg_nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
#ifdef LLVM_IR_JIT
    st->jitOutEntry = NULL;
#endif
    sqIntptr_t pf = arg_mc_entry[MethodCachePrimFunction];
#ifdef LLVM_IR_JIT
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_call_prim++;
        if (pf <= MaxQuickPrimitiveIndex) g_jit_prof_call_prim_quick++;
        llvmir_jit_prof_record_prim((Oop)arg_mc_entry[MethodCacheSelector],
                                    (Oop)arg_mc_entry[MethodCacheMethod], pf, arg_nargs, 0);
    }
#endif
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(argumentCount)      = (sqInt)arg_nargs;
    GIV(messageSelector)    = (sqInt)arg_mc_entry[MethodCacheSelector];
    GIV(newMethod)          = (usqInt)arg_mc_entry[MethodCacheMethod];
    GIV(lastMethodCacheProbeWrite) = (sqInt)(arg_mc_entry - GIV(methodCache));
    primitiveFunctionPointer = (void (*)())pf;
    if (pf <= MaxQuickPrimitiveIndex) {
        interpretGeneric(LLVMIR_HE_EXECUTE, 0);
        llvmir_write_out_state(st, 0);
        return;
    }
    GIV(primFailCode) = 0;
#ifdef LLVM_IR_JIT
    st->jitOutEntry = NULL;
#endif
    char *savedFP = arg_fp;
    char *savedSP = arg_sp + (uintptr_t)arg_nargs * 8;
    primitiveFunctionPointer();
    if ((!GIV(primFailCode) && !checkAllocFiller && GIV(nextProfileTick) <= 0
         && (GIV(framePointer) != savedFP || GIV(stackPointer) == savedSP))
        || llvmirAfterPrimitive(savedFP, savedSP)) {
        llvmir_write_out_state(st, 1);
#ifdef LLVM_IR_JIT
        if (GIV(framePointer) == savedFP && GIV(stackPointer) == savedSP && GIV(instructionPointer) == arg_ip) {
            llvmir_jit_try_retmap_after_prim(st, arg_ip);
        } else if (GIV(framePointer) != savedFP) {
            st->out_tos = 0;
            llvmir_jit_try_osr(st, 0);
        }
#endif
        return;
    }
    interpretGeneric(LLVMIR_HE_ACTIVATE, 0);
    llvmir_write_out_state(st, 0);
}

void
llvmir_rt_overflow(LLVMIRHotState *st, char *arg_ip_next, char *arg_sp, char *arg_fp, Oop arg_method)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip_next - 1;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
#ifdef __EMSCRIPTEN__
    if (ioHeartbeatPollCountdown < 0) {
        ioHeartbeatPoll();
    }
#else
    PHARO_POLL_HEARTBEAT();
#endif
    if (GIV(stackPointer) < GIV(stackLimit)) {
        sqInt allowSwitch = byteAt((sqInt)GIV(framePointer) + FoxIFrameFlags + 3)
            ? 1
            : canContextSwitchIfActivatingheader((sqInt)GIV(method), (sqInt)unsignedLongAt(GIV(method) + 8));
        handleStackOverflowOrEventAllowContextSwitch(allowSwitch);
    }
    llvmir_write_out_state(st, 1);
#ifdef LLVM_IR_JIT
    llvmir_jit_try_osr(st, 0);
#endif
}

void
llvmir_rt_events(LLVMIRHotState *st, char *arg_ip_next, char *arg_sp, char *arg_fp, Oop arg_method)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip_next - 1;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
#ifdef __EMSCRIPTEN__
    if (ioHeartbeatPollCountdown < 0) {
        ioHeartbeatPoll();
    }
#else
    PHARO_POLL_HEARTBEAT();
#endif
    if (GIV(stackPointer) < GIV(stackLimit)) {
        checkForEventsMayContextSwitch(1);
    }
    llvmir_write_out_state(st, 1);
#ifdef LLVM_IR_JIT
    llvmir_jit_try_osr(st, 1);
#endif
#ifdef LLVM_IR_AOT
#ifdef LLVM_IR_JIT
    if (!st->jitOutEntry)
#endif
    {
        llvmir_aot_check_osr(st);
    }
#endif
}

void
llvmir_rt_return(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method,
                 Oop arg_ret_val, uint32_t arg_is_caller_return)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    interpretGeneric(arg_is_caller_return ? LLVMIR_HE_CALLERRETURN : LLVMIR_HE_RETURN, (sqInt)arg_ret_val);
    llvmir_write_out_state(st, 0);
#ifdef LLVM_IR_JIT
    llvmir_jit_try_retmap_after_prim(st, st->out_ip - 1);
    if (!st->jitOutEntry) {
        st->out_tos = 0;
        llvmir_jit_try_osr(st, 0);
    }
#endif
}

/* Returns 1 if result is in st->out_tos (resume State 1), 0 if resumed in State 0,
 * 2 to enter the JIT at st->jitOutEntry in State 0, 3 to resume there in State 1 */
int32_t
llvmir_rt_arith_mixed(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t op = (uint32_t)(unsigned char)(*arg_ip);
    Oop r = *(Oop *)(arg_sp + 8);
    Oop a = *(Oop *)arg_sp;
#ifdef LLVM_IR_JIT
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_arith_op[op]++;
        g_jit_prof_arith_tags[(((uint32_t)r & 7U) << 3) | ((uint32_t)a & 7U)]++;
    }
#endif
    double x, y;
    uint32_t t;

    if ((r & a & 1) != 0) {
        goto fallback_generic;
    }
    t = (uint32_t)r & 7U;
    if (t == 4U) {
        x = spur64_sfloat_val(r);
    } else if (t == 1U) {
        if ((int64_t)((uint64_t)r << 9) >> 9 != r) goto fallback_generic;
        x = (double)(r >> 3);
    } else if (t == 0U && ((*(uint32_t *)(uintptr_t)r) & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_FLOAT_IDX) {
        memcpy(&x, (char *)(uintptr_t)r + 8, sizeof(x));
    } else {
        goto fallback_send;
    }

    t = (uint32_t)a & 7U;
    if (t == 4U) {
        y = spur64_sfloat_val(a);
    } else if (t == 1U) {
        if ((int64_t)((uint64_t)a << 9) >> 9 != a) goto fallback_generic;
        y = (double)(a >> 3);
    } else if (t == 0U && ((*(uint32_t *)(uintptr_t)a) & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_FLOAT_IDX) {
        memcpy(&y, (char *)(uintptr_t)a + 8, sizeof(y));
    } else {
        goto fallback_send;
    }

    double res_d;
    int cmp_res;
    switch (op) {
    case 96:  res_d = x + y; goto finish_float;
    case 97:  res_d = x - y; goto finish_float;
    case 104: res_d = x * y; goto finish_float;
    case 105: if (y == 0.0) goto fallback_generic; res_d = x / y; goto finish_float;
    case 98:  cmp_res = (x <  y); goto finish_cmp;
    case 99:  cmp_res = (x >  y); goto finish_cmp;
    case 100: cmp_res = (x <= y); goto finish_cmp;
    case 101: cmp_res = (x >= y); goto finish_cmp;
    case 102: cmp_res = (x == y); goto finish_cmp;
    case 103: cmp_res = (x != y); goto finish_cmp;
    default:  goto fallback_generic;
    }

finish_float:
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp + 16;
    GIV(method)             = (usqInt)arg_method;
    st->out_tos             = (Oop)floatObjectOf(res_d);
    llvmir_write_out_state(st, 1);
    return 1;

finish_cmp:
    st->out_ip     = arg_ip + 1;
    st->out_sp     = arg_sp + 16;
    st->out_fp     = arg_fp;
    st->out_method = arg_method;
    st->out_tos    = cmp_res ? st->trueObj : st->falseObj;
    return 1;

fallback_send: {
    uint32_t class_tag = (uint32_t)r & 7U;
    if (class_tag == 0U) {
        class_tag = (*(uint32_t *)(uintptr_t)r) & SPUR_CLASS_INDEX_MASK;
    }
    if (class_tag == SPUR_FWD_PUN) {
        goto fallback_generic;
    }
    Oop sel = *(Oop *)((char *)(uintptr_t)st->specialSelectorsOop + 8 + (size_t)(op - 96U) * 16U);
#ifdef LLVM_IR_AOT
    /* Direct Pass 3 AOT dispatch for non-SMI arithmetic/comparison methods (e.g. Point>>#+, #-):
     * avoids interpretGeneric + Pass 1 bytecode overhead on every call! */
    if (class_tag != 0U) {
        uint32_t h = LLVMIR_MCHASH((uint32_t)sel, class_tag);
        sqIntptr_t *mc_hit = NULL;
        for (int p = 0; p < 3; p++) {
            uint32_t off = (h >> p) & MethodCacheMask;
            sqIntptr_t *e = &GIV(methodCache)[off];
            if ((Oop)e[MethodCacheSelector] == sel && (uint32_t)e[MethodCacheClass] == class_tag) {
                mc_hit = e;
                break;
            }
        }
        if (mc_hit && mc_hit[MethodCachePrimFunction] == 0 && mc_hit[7] != 0) {
            uint32_t *w = (uint32_t *)mc_hit;
            uint32_t nn = w[11];
            uint32_t mc_na = (w[12] >> 8) & 255U;
            if (nn < 254U && mc_na == 1U) {
                LLVMIRAotFn fn = NULL;
#ifdef LLVM_IR_JIT
                if ((w[13] & LLVMIR_AOT_W13_FLAG) != 0U) {
                    uint32_t aidx = w[13] & LLVMIR_AOT_W13_IDX_MASK;
                    if (aidx < g_aot_count) {
                        LLVMIRAotSlot *as = LLVMIR_AOT_SLOT(aidx);
                        if (as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE) {
                            fn = (LLVMIRAotFn)as->e.aot_fn;
                            as->hits++;
                        }
                    }
                }
#else
                fn = (LLVMIRAotFn)mc_hit[7];
#endif
                if (fn != NULL && arg_sp - 48 - (uintptr_t)nn * 8U >= GIV(stackLimit)) {
                    Oop callee_m = (Oop)mc_hit[MethodCacheMethod];
                    Oop nil_v = (Oop)GIV(nilObj);
                    char *sp1 = arg_sp - 48;
                    *(char **)(sp1 + 40) = arg_ip;
                    *(char **)(sp1 + 32) = arg_fp;
                    *(Oop   *)(sp1 + 24) = callee_m;
                    *(Oop   *)(sp1 + 16) = nil_v;
                    *(uint64_t *)(sp1 + 8) = (uint64_t)(1U | (1U << 8));
                    *(Oop   *)(sp1 +  0) = r;
                    char *sp2 = sp1;
                    for (uint32_t k = 0; k < nn; k++) {
                        sp2 -= 8;
                        *(Oop *)sp2 = nil_v;
                    }
                    char *new_fp = sp1 + 32;
                    llvmir_sync_hot_state_fast(st);
#ifdef LLVM_IR_JIT
                    st->jitOutEntry = NULL;
#endif
                    int64_t ares = fn(st, sp2, new_fp, callee_m, 0);
                    if (ares != 7) {
                        st->out_ip     = arg_ip + 1;
                        st->out_sp     = arg_sp + 16;
                        st->out_fp     = arg_fp;
                        st->out_method = arg_method;
                        st->out_tos    = (Oop)ares;
                        return 1;
                    }
                    /* Bailout: callee wrote its out_* state. If it left an entry into JIT code
                     * (llvmir_rt_aot_tierup_jit, or an operation of its own that resumes in State 1
                     * and has moved its result from the stack to out_tos), continue there: State 1
                     * passes out_tos, which State 0 code ignores. Otherwise let Pass 1 continue! */
#ifdef LLVM_IR_JIT
                    if (st->jitOutEntry) return 3;
#endif
                    return 0;
                }
            }
        }
    }
#endif
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(messageSelector)    = (sqInt)sel;
    GIV(argumentCount)      = 1;
    interpretGeneric(LLVMIR_HE_SEND, (sqInt)class_tag);
#ifdef LLVM_IR_JIT
    if (op == 102U || op == 103U) {
        llvmir_jit_promote_mc(sel, class_tag);
    }
#endif
    llvmir_write_out_state(st, 0);
#ifdef LLVM_IR_JIT
    if (st->out_fp != arg_fp) {
        llvmir_jit_try_osr(st, 0);
        if (st->jitOutEntry) return 2;
    } else if (llvmir_jit_try_resume_after_arith(st, arg_ip, arg_sp, arg_fp, arg_method)) {
        return 3;
    }
#endif
    return 0;
}

fallback_generic:
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    interpretGeneric(LLVMIR_HE_DISPATCH, 0);
    llvmir_write_out_state(st, 0);
#ifdef LLVM_IR_JIT
    if (llvmir_jit_try_resume_after_arith(st, arg_ip, arg_sp, arg_fp, arg_method)) return 3;
#endif
    return 0;
}

void
llvmir_rt_float_box(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method, double arg_val)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    st->out_tos             = (Oop)floatObjectOf(arg_val);
    llvmir_write_out_state(st, 1);
}

void
llvmir_rt_marry_this_context(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    st->out_tos             = (Oop)marryFrameSP(arg_fp, arg_sp);
    llvmir_write_out_state(st, 1);
}

void
llvmir_rt_marry_for_closure(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method, uint32_t arg_num_copied)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    marryFrameSP(arg_fp, arg_sp + (uintptr_t)arg_num_copied * 8);
    llvmir_write_out_state(st, 0);
}

void
llvmir_rt_context_ivar(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method, uint32_t arg_idx)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop rcvr = *(Oop *)(arg_fp + FoxIFReceiver);
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip + 2;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    st->out_tos             = (Oop)instVarofContext((sqInt)arg_idx, (sqInt)rcvr);
    llvmir_write_out_state(st, 0);
}

#ifdef LLVM_IR_JIT
/* RSB-preserving Pass 2 JIT leaf helpers for frame marriage & Context ivar reads.
 * marryFrameSP / instVarofContext allocate only from Spur's ee reserve and never
 * invoke GC synchronously, so the JIT caller's frame, registers, and RSB stay intact. */
void
llvmir_rt_marry_for_closure_leaf(LLVMIRHotState *st, char *arg_sp, char *arg_fp, Oop arg_method, uint32_t arg_num_copied)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    (void)st;
    GIV(framePointer) = arg_fp;
    GIV(stackPointer) = arg_sp;
    GIV(method)       = (usqInt)arg_method;
    marryFrameSP(arg_fp, arg_sp + (uintptr_t)arg_num_copied * 8);
}

Oop
llvmir_rt_marry_this_context_leaf(LLVMIRHotState *st, char *arg_sp, char *arg_fp, Oop arg_method)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    (void)st;
    GIV(framePointer) = arg_fp;
    GIV(stackPointer) = arg_sp;
    GIV(method)       = (usqInt)arg_method;
    return (Oop)marryFrameSP(arg_fp, arg_sp);
}

Oop
llvmir_rt_context_ivar_leaf(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method, uint32_t arg_idx)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    (void)st;
    Oop rcvr = *(Oop *)(arg_fp + FoxIFReceiver);
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip + 2;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    return (Oop)instVarofContext((sqInt)arg_idx, (sqInt)rcvr);
}
#endif

#ifdef LLVM_IR_AOT
/* =========================================================================
 * Pass 3 AOT Runtime Helpers (called from aot_pass3.o)
 * ========================================================================= */

/* Populate StackInterpreter's 64-entry atCache when primitiveAt/primitiveStringAt/
 * primitiveAtPut/primitiveStringAtPut succeeds from AOT, so subsequent accesses inside
 * AOT loops (e.g. Integer>>benchmark, String>>findString:) hit bc_send_at / bc_send_at_put
 * 100% inline in SSA registers with zero C calls! */
static inline void
llvmir_aot_populate_at_cache(Oop rcvr, Oop sel, sqIntptr_t pf, uint32_t lookup_class_tag)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    int is_put = 0, is_str = 0;
    if (pf == (sqIntptr_t)primitiveAt) {
        is_put = 0; is_str = 0;
    } else if (pf == (sqIntptr_t)primitiveStringAt) {
        is_put = 0; is_str = 1;
    } else if (pf == (sqIntptr_t)primitiveAtPut) {
        is_put = 1; is_str = 0;
    } else if (pf == (sqIntptr_t)primitiveStringAtPut) {
        is_put = 1; is_str = 1;
    } else {
        return;
    }
    /* atCache is keyed solely by receiver oop and used exclusively by bytecodePrimAt (#at:)
     * and bytecodePrimAtPut (#at:put:). NEVER populate it from #basicAt:, #byteAt:, or any
     * other selector that happens to bind to primitiveAt/primitiveAtPut, or from a super send
     * whose lookup_class_tag differs from rcvr's class index, otherwise ByteStrings or
     * subclasses overriding #at:/#at:put: (e.g. ColorArray>>at: ^ super at: i) would get poisoned! */
    Oop ssel = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8 + SpecialSelectors * 8));
    Oop expected_sel = *(Oop *)((char *)(uintptr_t)ssel + 8 + (size_t)(is_put ? 17U : 16U) * 16U);
    if (sel != expected_sel) return;
    if (!OOP_IS_PTR(rcvr)) return;
    uint32_t h0 = *(uint32_t *)(uintptr_t)rcvr;
    if (is_put && (h0 & SPUR_IMMUTABLE_BIT) != 0U) return;
    uint32_t ci = h0 & SPUR_CLASS_INDEX_MASK;
    if (ci == 0U || ci == SPUR_FWD_PUN || ci == SPUR_CLASS_CONTEXT_IDX || ci != lookup_class_tag) return;
    uint32_t fmt = (h0 >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)rcvr + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)rcvr - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t total_len;
    uint64_t cache_fmt;
    if (is_str) {
        if (fmt < SPUR_FMT_FIRST_BYTE || fmt >= SPUR_FMT_FIRST_METHOD) return;
        total_len = (ns << 3) - (uint64_t)(fmt & 7U);
        cache_fmt = (uint64_t)fmt + 32ULL;
    } else if (fmt == 2U) {
        /* Pure indexable pointer Array (format 2 strictly guarantees 0 fixed fields;
         * note format 4 WeakArray CAN have fixed fields, e.g. WeakValueAssociation!) */
        total_len = ns;
        cache_fmt = 2ULL;
    } else if (fmt >= SPUR_FMT_FIRST_BYTE && fmt < SPUR_FMT_FIRST_METHOD) {
        /* Pure ByteArray (0 fixed fields) */
        total_len = (ns << 3) - (uint64_t)(fmt & 7U);
        cache_fmt = (uint64_t)fmt;
    } else {
        return;
    }
    sqInt atIx = LLVMIR_ATIX((sqInt)rcvr) + (is_put ? AtPutBase : 0);
    GIV(atCache)[atIx + AtCacheOop] = (sqInt)rcvr;
    GIV(atCache)[atIx + AtCacheSize] = (sqInt)total_len;
    GIV(atCache)[atIx + AtCacheFmt] = (sqInt)cache_fmt;
    GIV(atCache)[atIx + AtCacheFixedFields] = 0;
}

/* Handle a back-edge event/heartbeat check from AOT without wasted OSR hashing.
 * Returns 1 to stay in AOT (caller reloads temps/stack/method), 0 to bail to Pass 1. */
static inline int
llvmir_aot_stay_allowed_after_safepoint(Oop cur_method, uint64_t ep0, uint64_t rg0)
{
    if (__builtin_expect(g_aot_epoch != ep0, 0)) {
        return 0;
    }
    if (__builtin_expect(g_orc_retire_gen == rg0, 1)) {
        return 1;
    }
    if (g_orc_retire_gen - rg0 > 1ULL || !OOP_IS_PTR(cur_method)) {
        return 0;
    }
    int32_t aidx = llvmir_aot_lookup_index_ro(cur_method);
    if (aidx < 0) {
        return 0;
    }
    return LLVMIR_AOT_SLOT((uint32_t)aidx)->e.hash != g_orc_last_retired_hash;
}

LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE int32_t
llvmir_rt_aot_events(LLVMIRHotState *st, char *arg_ip_next, char *arg_sp, char *arg_fp,
                     Oop arg_method, uint32_t arg_bc_off)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint64_t ep0 = g_aot_epoch;
    uint64_t rg0 = g_orc_retire_gen;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip_next - 1;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
#ifdef __EMSCRIPTEN__
    if (ioHeartbeatPollCountdown < 0) {
        ioHeartbeatPoll();
    }
#else
    PHARO_POLL_HEARTBEAT();
#endif
    if (GIV(stackPointer) < GIV(stackLimit)) {
        checkForEventsMayContextSwitch(1);
    }
    if (GIV(framePointer) == arg_fp
        && GIV(stackPointer) == arg_sp
        && GIV(instructionPointer) + 1 == (char *)(uintptr_t)GIV(method) + (uintptr_t)arg_bc_off
        && *(Oop *)(arg_fp - 8) == (Oop)GIV(method)
        && llvmir_aot_stay_allowed_after_safepoint((Oop)GIV(method), ep0, rg0)) {
        llvmir_sync_hot_state_fast(st);
        return 1;
    }
    llvmir_write_out_state(st, 1);
    return 0;
}

/* Execute a C primitive from AOT. Returns 1 (stay in AOT, result in st->out_tos)
 * or 0 (bail out to Pass 1 with st->out_* set). */
LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE int32_t
llvmir_rt_aot_prim(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method,
                   sqIntptr_t *arg_mc_entry, uint32_t arg_nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint64_t ep0 = g_aot_epoch;
    uint64_t rg0 = g_orc_retire_gen;
    sqInt sc0 = GIV(statScavenges);
    sqInt gc0 = GIV(statFullGCs);
    ptrdiff_t ip_off = arg_ip - (char *)(uintptr_t)arg_method;
    sqIntptr_t pf = arg_mc_entry[MethodCachePrimFunction];
    Oop sel_before = (Oop)arg_mc_entry[MethodCacheSelector];
    uint32_t class_before = (uint32_t)arg_mc_entry[MethodCacheClass];
    Oop rcvr_before = *(Oop *)(arg_sp + (uintptr_t)arg_nargs * 8);
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(argumentCount)      = (sqInt)arg_nargs;
    GIV(messageSelector)    = (sqInt)sel_before;
    GIV(newMethod)          = (usqInt)arg_mc_entry[MethodCacheMethod];
    GIV(lastMethodCacheProbeWrite) = (sqInt)(arg_mc_entry - GIV(methodCache));
    primitiveFunctionPointer = (void (*)())pf;
    if (pf <= MaxQuickPrimitiveIndex) {
        interpretGeneric(LLVMIR_HE_EXECUTE, 0);
        llvmir_write_out_state(st, 0);
        g_aot_stat_prim_bails++;
        return 0;
    }
    GIV(primFailCode) = 0;
    char *savedFP = arg_fp;
    char *savedSP = arg_sp + (uintptr_t)arg_nargs * 8;
    primitiveFunctionPointer();
    if ((!GIV(primFailCode) && !checkAllocFiller && GIV(nextProfileTick) <= 0
         && (GIV(framePointer) != savedFP || GIV(stackPointer) == savedSP))
        || llvmirAfterPrimitive(savedFP, savedSP)) {
        if (GIV(framePointer) == savedFP && GIV(stackPointer) == savedSP
            && GIV(instructionPointer) == (char *)(uintptr_t)GIV(method) + ip_off
            && *(Oop *)(savedFP - 8) == (Oop)GIV(method)
            && llvmir_aot_stay_allowed_after_safepoint((Oop)GIV(method), ep0, rg0)) {
            if (GIV(statScavenges) == sc0 && GIV(statFullGCs) == gc0) {
                llvmir_aot_populate_at_cache(rcvr_before, sel_before, pf, class_before);
            }
            llvmir_sync_hot_state_fast(st);
            st->out_tos = *(Oop *)savedSP;
            g_aot_stat_prim_stays++;
            return 1;
        }
        if (GIV(framePointer) != savedFP) {
            if (OOP_IS_PTR((Oop)GIV(method))) {
                llvmir_aot_observe_eden_if_in_eden((Oop)GIV(method));
            }
#ifndef __EMSCRIPTEN__
            /* If primitiveMultiDispatch activated a fresh unmarried non-block AOT target_m,
             * run target_m's AOT native code directly so the AOT caller never bails to Pass 1!
             * Bound live recursion depth via both StackPage frame depth and live C-stack
             * displacement from interpret()'s stack-allocated `st` (longjmp-safe, cap 64 / 128 KB). */
            char *nfp = GIV(framePointer);
            uintptr_t cur_c_sp  = (uintptr_t)&ep0;
            uintptr_t base_c_sp = (uintptr_t)st;
            if (pf == (sqIntptr_t)llvmir_prim_multi_dispatch
                && *(void **)nfp == (void *)savedFP
                && base_c_sp > cur_c_sp
                && (base_c_sp - cur_c_sp) < (128U * 1024U)
                && *(uint8_t *)(nfp - 22) == 0U && *(uint8_t *)(nfp - 21) == 0U
                && g_aot_epoch == ep0) {
                uint32_t next_depth = (uint32_t)((base_c_sp - cur_c_sp) >> 11) + 1U;
                uint32_t page_depth = 0U;
                for (char *wfp = nfp; wfp != NULL && page_depth < 64U; wfp = *(char **)wfp) {
                    page_depth++;
                }
                if (page_depth > next_depth) {
                    next_depth = page_depth;
                }
                Oop nm = (Oop)GIV(method);
                if (next_depth < 64U && OOP_IS_PTR(nm)) {
                    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)nm + 8);
                    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
                    if (GIV(instructionPointer) + 1 == (char *)(uintptr_t)nm + bc_start) {
                        int32_t aidx = llvmir_aot_lookup_index(nm);
                        if (aidx >= 0) {
                            LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
                            if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
                                && as->e.aot_fn != NULL) {
                                llvmir_sync_hot_state_fast(st);
                                as->hits++;
                                LLVMIRAotFn fn = (LLVMIRAotFn)as->e.aot_fn;
                                int64_t ares = fn(st, GIV(stackPointer), nfp, nm, next_depth);
                                if (ares != 7
                                    && llvmir_aot_stay_allowed_after_safepoint(*(Oop *)(savedFP - 8), ep0, rg0)) {
                                    llvmir_sync_hot_state_fast(st);
                                    st->out_tos = (Oop)ares;
                                    g_aot_stat_prim_stays++;
                                    return 1;
                                }
                                if (ares == 7) {
                                    g_aot_stat_prim_bail_sw++;
                                    g_aot_stat_prim_bails++;
                                    return 0;
                                }
                                char *cip = *(char **)(nfp + 8);
                                Oop cm = *(Oop *)(savedFP - 8);
                                *(Oop *)savedSP = (Oop)ares;
                                llvmir_sync_hot_state_fast(st);
#ifdef LLVM_IR_JIT
                                st->jitOutEntry = NULL;
#endif
                                st->out_ip = cip + 1;
                                st->out_sp = savedSP;
                                st->out_fp = savedFP;
                                st->out_method = cm;
                                st->aotOutEntry = NULL;
                                st->aotOutPc = 0U;
                                st->aotOutEpoch = 0ULL;
                                g_aot_stat_prim_bail_ep++;
                                g_aot_stat_prim_bails++;
                                return 0;
                            }
                        }
                    }
                }
            }
#endif
            g_aot_stat_prim_bail_sw++;
        } else if (g_aot_epoch != ep0) {
            g_aot_stat_prim_bail_ep++;
        } else {
            g_aot_stat_prim_bail_ip++;
        }
        llvmir_write_out_state(st, 1);
#ifdef LLVM_IR_JIT
        if (GIV(framePointer) != savedFP) {
            st->out_tos = 0;
            llvmir_jit_try_osr(st, 0);
        }
#endif
        g_aot_stat_prim_bails++;
        return 0;
    }
    interpretGeneric(LLVMIR_HE_ACTIVATE, 0);
    llvmir_write_out_state(st, 0);
    g_aot_stat_prim_bail_fail++;
    g_aot_stat_prim_bails++;
    return 0;
}

/* Handle a methodCache miss from AOT. Returns:
 *   1 = inline primitive OR newly-cached AOT callee succeeded without epoch invalidation
 *       (result in st->out_tos, caller stays in AOT!)
 *   0 = bail out to Pass 1 with st->out_* set (may also set st->aotOutEntry for 1st-call AOT!) */

LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE int32_t
llvmir_rt_aot_send_miss(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method,
                        Oop arg_selector, uint32_t arg_class_tag, uint32_t arg_nargs, uint32_t arg_depth)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint64_t ep0 = g_aot_epoch;
    uint64_t rg0 = g_orc_retire_gen;
    sqInt sc0 = GIV(statScavenges);
    sqInt gc0 = GIV(statFullGCs);
    ptrdiff_t ip_off = arg_ip - (char *)(uintptr_t)arg_method;
    Oop rcvr_before = *(Oop *)(arg_sp + (uintptr_t)arg_nargs * 8);
    char *savedSP = arg_sp + (uintptr_t)arg_nargs * 8;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(messageSelector)    = (sqInt)arg_selector;
    GIV(argumentCount)      = (sqInt)arg_nargs;
    interpretGeneric(LLVMIR_HE_SEND, (sqInt)arg_class_tag);
    if (GIV(framePointer) == arg_fp
        && GIV(stackPointer) == savedSP
        && GIV(instructionPointer) == (char *)(uintptr_t)GIV(method) + ip_off + 1
        && *(Oop *)(arg_fp - 8) == (Oop)GIV(method)
        && llvmir_aot_stay_allowed_after_safepoint((Oop)GIV(method), ep0, rg0)) {
        if (GIV(statScavenges) == sc0 && GIV(statFullGCs) == gc0) {
            llvmir_aot_populate_at_cache(rcvr_before, arg_selector, (sqIntptr_t)primitiveFunctionPointer, arg_class_tag);
        }
        llvmir_sync_hot_state_fast(st);
        st->out_tos = *(Oop *)savedSP;
        g_aot_stat_miss_stays++;
        return 1;
    }
    /* If send_miss activated a fresh unmarried non-block AOT callee on the same StackPage,
     * run it directly so the AOT caller (e.g. Integer>>benchmark calling atAllPut:) stays in AOT! */
    char *nfp = GIV(framePointer);
    if (nfp != arg_fp && OOP_IS_PTR((Oop)GIV(method))) {
        llvmir_aot_observe_eden_if_in_eden((Oop)GIV(method));
    }
    if (nfp != arg_fp && *(void **)nfp == (void *)arg_fp && arg_depth < 64U
        && *(uint8_t *)(nfp - 22) == 0U && *(uint8_t *)(nfp - 21) == 0U
        && g_aot_epoch == ep0) {
        Oop nm = (Oop)GIV(method);
        if (OOP_IS_PTR(nm)) {
            uint64_t hd = *(uint64_t *)((char *)(uintptr_t)nm + 8);
            uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
            if (GIV(instructionPointer) == (char *)(uintptr_t)nm + bc_start) {
                int32_t aidx = llvmir_aot_lookup_index(nm);
                if (aidx >= 0) {
                    LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
                    if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
                        && as->e.aot_fn != NULL) {
                        llvmir_sync_hot_state_fast(st);
                        as->hits++;
                        LLVMIRAotFn fn = (LLVMIRAotFn)as->e.aot_fn;
                        int64_t ares = fn(st, GIV(stackPointer), nfp, nm, arg_depth + 1U);
                        if (ares != 7
                            && llvmir_aot_stay_allowed_after_safepoint(*(Oop *)(arg_fp - 8), ep0, rg0)) {
                            llvmir_sync_hot_state_fast(st);
                            st->out_tos = (Oop)ares;
                            g_aot_stat_miss_stays++;
                            return 1;
                        }
                        if (ares == 7) {
                            /* Callee already wrote st->out_* */
                            g_aot_stat_miss_bails++;
                            return 0;
                        }
                        /* Callee succeeded but epoch changed -> resume caller in Pass 1 State 0 */
                        char *cip = *(char **)(nfp + 8);
                        Oop cm = *(Oop *)(arg_fp - 8);
                        *(Oop *)savedSP = (Oop)ares;
                        llvmir_sync_hot_state_fast(st);
#ifdef LLVM_IR_JIT
                        st->jitOutEntry = NULL;
#endif
                        st->out_ip = cip + 1;
                        st->out_sp = savedSP;
                        st->out_fp = arg_fp;
                        st->out_method = cm;
                        st->aotOutEntry = NULL;
                        st->aotOutPc = 0U;
                        st->aotOutEpoch = 0ULL;
                        g_aot_stat_miss_bails++;
                        return 0;
                    }
                }
            }
        }
    }
    llvmir_write_out_state(st, 0);
#ifdef LLVM_IR_JIT
    if (st->out_fp != arg_fp && !st->aotOutEntry) {
        st->out_tos = 0;
        llvmir_jit_try_osr(st, 0);
    }
#endif
    g_aot_stat_miss_bails++;
    return 0;
}

#ifdef __EMSCRIPTEN__
/* Out-of-line WebAssembly Pass 3 AOT entry wrapper with V8 anti-inlining size barrier:
 * keeps ALL AOT call_indirect sites out of llvmir_trampoline_run/interpret() so V8's
 * wasm-inlining-call-indirect never bloats or degrades register allocation in the Pass 1
 * bytecode loop! Returns 1 (result in st->out_tos, caller frame popped into st->out_*)
 * or 0 (bailed out to Pass 1 with st->out_* already populated by callee). */
static volatile int g_llvmir_wasm_noinline_filler;
__attribute__((noinline)) int32_t
llvmir_rt_wasm_aot_enter(LLVMIRHotState *st, void *fn_ptr, char *sp2, char *nfp,
                         Oop callee_m, uint32_t dpc, sqIntptr_t *mc_e)
{
    if (__builtin_expect(!fn_ptr, 0)) {
        uint64_t hd = *(uint64_t *)((char *)(uintptr_t)callee_m + 8U);
        uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
        uint32_t pc_off = (dpc >> 8);
        if (pc_off > 0U) pc_off -= 1U;
        st->out_ip     = (char *)(uintptr_t)callee_m + bcs + pc_off;
        st->out_sp     = sp2;
        st->out_fp     = nfp;
        st->out_method = callee_m;
        return 0;
    }
    LLVMIRAotFn fn = (LLVMIRAotFn)fn_ptr;
    int64_t ares = fn(st, sp2, nfp, callee_m, dpc);
    if (__builtin_expect(ares == 0x7FFFFFFFLL, 0)) {
#define LLVMIR_F8 g_llvmir_wasm_noinline_filler = 1; g_llvmir_wasm_noinline_filler = 2; \
                  g_llvmir_wasm_noinline_filler = 3; g_llvmir_wasm_noinline_filler = 4; \
                  g_llvmir_wasm_noinline_filler = 5; g_llvmir_wasm_noinline_filler = 6; \
                  g_llvmir_wasm_noinline_filler = 7; g_llvmir_wasm_noinline_filler = 8;
        LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8
        LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8 LLVMIR_F8
#undef LLVMIR_F8
    }
    if (__builtin_expect(ares != 7, 1)) {
        if (mc_e && (Oop)mc_e[MethodCacheMethod] == callee_m) {
            int32_t *w = (int32_t *)mc_e;
            if (w[13] != -4) w[13] = -4;
        }
        uint32_t fl = *(uint32_t *)(nfp - 24);
        uint32_t na = (fl >> 8) & 255U;
        char *cfp = *(char **)nfp;
        char *cip = *(char **)(nfp + 8);
        st->out_ip     = cip + 1;
        st->out_sp     = nfp + (uintptr_t)na * 8U + 24U;
        st->out_fp     = cfp;
        st->out_method = *(Oop *)(cfp - 8);
        st->out_tos    = (Oop)ares;
        return 1;
    }
    if (mc_e && (Oop)mc_e[MethodCacheMethod] == callee_m) {
        int32_t *w = (int32_t *)mc_e;
        /* Count up from -4 toward 0; at 0, Pass 1 skips AOT for this bailout-heavy cache slot
         * while e[7] stays intact for AOT->AOT calls! */
        if (w[13] < 0) w[13]++;
    }
    return 0;
}
#endif
#endif

#ifdef LLVM_IR_JIT
#include "jit_pass2.inc"
#endif

#if defined(LLVM_IR_AOT) && defined(LLVM_IR_JIT)
/* Hybrid JIT+AOT: tier up a hot recursive or frequently-called AOT callee into
 * Pass 2 Copy-and-Patch JIT (monomorphic inline PICs + hardware RSB call/ret!).
 * Returns 1 to stay in AOT (if Pass 2 declined the method; cnt stays 0 so zero retries),
 * or 0 to bail out of AOT into st->jitOutEntry (Pass 2 JIT Entry 0)! */
LLVMIR_AOT_COLD_CC LLVMIR_AOT_COLD_NOINLINE int32_t
llvmir_rt_aot_tierup_jit(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp,
                         Oop arg_method, sqIntptr_t *arg_mc_entry, uint32_t arg_nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    (void)arg_method;
    Oop callee_m = (Oop)arg_mc_entry[MethodCacheMethod];
    uint32_t *w = (uint32_t *)arg_mc_entry;
    uint32_t ip_off = w[10];
    uint32_t nn = w[11];
    uint64_t fg = g_jit_stat_flushes;
    LLVMIRJitMethod *jm = llvmir_jit_compile_method(callee_m);
    if (g_jit_stat_flushes != fg) {
        llvmir_sync_hot_state(st);
    }
    if (!jm || !jm->code) {
        /* Pass 2 declined: keep w[13] = 0x80000000 | aidx (cnt == 0) and continue in AOT! */
        return 1;
    }
    if (arg_mc_entry[MethodCacheMethod] == (sqInt)callee_m) {
        arg_mc_entry[7] = (sqIntptr_t)jm->code;
        w[13] = 0U;
    }
    /* Push exact real StackPage frame for the newly-JITted callee */
    Oop rcvr = *(Oop *)(arg_sp + (size_t)arg_nargs * 8U);
    Oop nil_v = (Oop)GIV(nilObj);
    char *sp1 = arg_sp - 48;
    *(char **)(sp1 + 40) = arg_ip;
    *(char **)(sp1 + 32) = arg_fp;
    *(Oop   *)(sp1 + 24) = callee_m;
    *(Oop   *)(sp1 + 16) = nil_v;
    *(uint64_t *)(sp1 + 8) = (uint64_t)(1U | (arg_nargs << 8));
    *(Oop   *)(sp1 +  0) = rcvr;
    char *sp2 = sp1;
    for (uint32_t k = 0; k < nn; k++) {
        sp2 -= 8;
        *(Oop *)sp2 = nil_v;
    }
    char *new_fp = sp1 + 32;
    char *new_ip = (char *)(uintptr_t)callee_m + ip_off;
    if (sp2 < GIV(stackLimit)) {
        GIV(framePointer)       = new_fp;
        GIV(instructionPointer) = new_ip - 1;
        GIV(stackPointer)       = sp2;
        GIV(method)             = (usqInt)callee_m;
        PHARO_POLL_HEARTBEAT();
        if (GIV(stackPointer) < GIV(stackLimit)) {
            sqInt allowSwitch = canContextSwitchIfActivatingheader(
                (sqInt)callee_m, (sqInt)unsignedLongAt(callee_m + 8));
            handleStackOverflowOrEventAllowContextSwitch(allowSwitch);
        }
        llvmir_write_out_state(st, 1);
        llvmir_jit_try_osr(st, 0);
        return 0;
    }
    st->out_ip      = new_ip;
    st->out_sp      = sp2;
    st->out_fp      = new_fp;
    st->out_method  = callee_m;
    st->out_tos     = 0;
    st->jitOutEntry = jm->code;
    return 0;
}
#endif

static float *
llvmir_prim_words32_data(Oop o, int64_t *out_len)
{
    if (o == 0 || !OOP_IS_PTR(o)) return NULL;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return NULL;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 10U || fmt > 11U) return NULL;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)o + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)o - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    if (out_len) *out_len = (ns == 0ULL) ? 0 : (int64_t)((ns << 1) - (uint64_t)(fmt & 1U));
    return (float *)((char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
}

static double *
llvmir_prim_words64_data(Oop o, int64_t *out_len)
{
    if (o == 0 || !OOP_IS_PTR(o)) return NULL;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return NULL;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt != 9U) return NULL;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)o + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)o - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    if (out_len) *out_len = (int64_t)ns;
    return (double *)((char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
}

static int32_t
llvmir_prim_extract_double(Oop o, double *out_val)
{
    uint32_t tag = (uint32_t)o & 7U;
    if (tag == SPUR_SFLOAT_TAG) {
        if (out_val) *out_val = spur64_sfloat_val(o);
        return 1;
    }
    if (o != 0 && OOP_IS_PTR(o)) {
        uint32_t h = *(const uint32_t *)(uintptr_t)o;
        if ((h & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_FLOAT_IDX) {
            if (out_val) memcpy(out_val, (const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE, sizeof(double));
            return 1;
        }
    }
    return 0;
}

#ifndef __EMSCRIPTEN__
/* =========================================================================
 * Milestone M9a: Exported Dynamic ORC JIT VM Interface (llvmir_orc_abi.h)
 * ========================================================================= */
#ifdef LLVM_IR_AOT
extern void llvmir_aot_exec_e0(void);

static void
llvmir_aot_flush_vm_caches(int bump_epoch)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    for (sqInt i = 1; i <= MethodCacheSize; i += 1) {
        GIV(methodCache)[i] = 0;
    }
    GIV(lastMethodCacheProbeWrite) = 0;
    for (sqInt i = 1; i <= AtCacheTotalSize; i += 1) {
        GIV(atCache)[i] = 0;
    }
    if (g_hot_state_synced_ptr != NULL) {
        LLVMIRHotState *synced = (LLVMIRHotState *)(uintptr_t)g_hot_state_synced_ptr;
        synced->aotOutEntry = NULL;
        synced->aotOutPc    = 0U;
        synced->aotOutEpoch = 0ULL;
    }
#ifdef LLVM_IR_JIT
    llvmir_jit_flush_all_impl(bump_epoch, bump_epoch);
#else
    llvmir_mm_flush_cache();
    if (bump_epoch) {
        llvmir_aot_invalidate_all();
    }
#endif
}

static int
llvmir_aot_free_list_reserve(uint32_t extra)
{
    if (extra == 0U) return 1;
    if (g_aot_free_count > LLVMIR_AOT_MAX_SLOTS - extra) return 0;
    uint32_t needed = g_aot_free_count + extra;
    if (needed <= g_aot_free_cap) return 1;
    uint32_t new_cap = (g_aot_free_cap == 0U) ? 64U : g_aot_free_cap;
    while (new_cap < needed && new_cap < LLVMIR_AOT_MAX_SLOTS) {
        new_cap = (new_cap <= LLVMIR_AOT_MAX_SLOTS / 2U) ? (new_cap * 2U) : LLVMIR_AOT_MAX_SLOTS;
    }
    if (new_cap < needed) return 0;
    int32_t *nbuf = (int32_t *)realloc(g_aot_free_slots, (size_t)new_cap * sizeof(int32_t));
    if (!nbuf) return 0;
    g_aot_free_slots = nbuf;
    g_aot_free_cap   = new_cap;
    return 1;
}

static int
llvmir_aot_free_list_push(int32_t slot_idx)
{
    if (!llvmir_aot_free_list_reserve(1U)) return 0;
    g_aot_free_slots[g_aot_free_count++] = slot_idx;
    return 1;
}

static void
llvmir_aot_restore_shadowed_static(int32_t live_slot_idx)
{
    int32_t static_idx = llvmir_aot_get_shadowed_static(live_slot_idx);
    llvmir_aot_set_shadowed_static(live_slot_idx, -1);
    if (static_idx < 0 || (uint32_t)static_idx >= g_aot_count || !g_aot_htab) {
        return;
    }
    const LLVMIRAotSlot *ss = LLVMIR_AOT_SLOT((uint32_t)static_idx);
    if (ss->state != LLVMIR_AOT_SLOT_STATIC) {
        return;
    }
    if (ss->e.bc_bytes != NULL && ss->e.bc_len > 0U
        && llvmir_aot_htab_find_pos(ss->e.hash, ss->e.header_oop, ss->e.bc_len, ss->e.bc_bytes) < 0) {
        if ((g_aot_live + g_aot_tomb + 1U) * 2U >= g_aot_htab_size) {
            uint32_t new_size = g_aot_htab_size;
            if ((g_aot_live + 1U) * 2U >= g_aot_htab_size && new_size < (LLVMIR_AOT_MAX_SLOTS * 4U)) {
                new_size *= 2U;
            }
            if (!llvmir_aot_htab_rehash(new_size)) {
                return;
            }
        }
        llvmir_aot_htab_insert_raw(g_aot_htab, g_aot_htab_mask, g_aot_htab_size, static_idx);
        g_aot_live++;
        llvmir_aot_bloom_add(ss->e.header_oop, ss->e.bc_len, ss->e.bc_bytes[0]);
    }
}

static void
llvmir_orc_get_layout_versioned(LLVMIRVMLayoutInfo *out, uint32_t abi_ver)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->abi_version               = abi_ver;
    out->ptr_size                  = (uint32_t)sizeof(void *);
#ifdef LLVM_IR_JIT
    out->has_jit                   = 1U;
#else
    out->has_jit                   = 0U;
#endif
    out->has_aot                   = 1U;
    out->hot_state_size            = (uint32_t)sizeof(LLVMIRHotState);
    out->aot_entry_size            = (uint32_t)sizeof(LLVMIRAotEntry);
    out->aot_slot_size             = (uint32_t)sizeof(LLVMIRAotSlot);
    out->off_stackLimitPtr         = (uint32_t)offsetof(LLVMIRHotState, stackLimitPtr);
    out->off_nilObj                = (uint32_t)offsetof(LLVMIRHotState, nilObj);
    out->off_falseObj              = (uint32_t)offsetof(LLVMIRHotState, falseObj);
    out->off_trueObj               = (uint32_t)offsetof(LLVMIRHotState, trueObj);
    out->off_methodCache           = (uint32_t)offsetof(LLVMIRHotState, methodCache);
    out->off_classTableFirstPage   = (uint32_t)offsetof(LLVMIRHotState, hiddenRootsObj);
    out->off_out_ip                = (uint32_t)offsetof(LLVMIRHotState, out_ip);
    out->off_out_sp                = (uint32_t)offsetof(LLVMIRHotState, out_sp);
    out->off_out_fp                = (uint32_t)offsetof(LLVMIRHotState, out_fp);
    out->off_out_method            = (uint32_t)offsetof(LLVMIRHotState, out_method);
    out->off_out_tos               = (uint32_t)offsetof(LLVMIRHotState, out_tos);
    out->off_aotOutEntry           = (uint32_t)offsetof(LLVMIRHotState, aotOutEntry);
    out->off_aotEpochPtr           = (uint32_t)offsetof(LLVMIRHotState, aotEpochPtr);
    out->off_aotOutPc              = (uint32_t)offsetof(LLVMIRHotState, aotOutPc);
    out->off_aotArrayClassIdx      = (uint32_t)offsetof(LLVMIRHotState, aotArrayClassIdx);
    out->off_aotByteArrayClassIdx  = (uint32_t)offsetof(LLVMIRHotState, aotByteArrayClassIdx);
    out->off_aotByteStringClassIdx = (uint32_t)offsetof(LLVMIRHotState, aotByteStringClassIdx);
    out->off_aotFloat32ArrayClassIdx = (uint32_t)offsetof(LLVMIRHotState, aotFloat32ArrayClassIdx);
    out->off_aotFloat64ArrayClassIdx = (uint32_t)offsetof(LLVMIRHotState, aotFloat64ArrayClassIdx);
    out->off_aotWordArrayClassIdx  = (uint32_t)offsetof(LLVMIRHotState, aotWordArrayClassIdx);
    out->off_aotFastFlagsPtr       = (uint32_t)offsetof(LLVMIRHotState, aotFastFlags);
    out->off_aotSelFlagsPtr        = (uint32_t)offsetof(LLVMIRHotState, aotSelFlags);
    /* No Int32Array/IntegerArray classIndex slot exists in LLVMIRHotState; IntegerArray uses primIntegerAt/Put. */
    out->off_aotInt32ArrayClassIdx = 0xFFFFFFFFU;
    out->aot_bailout_sentinel      = 7U;
    out->aot_max_depth             = 64U;

    const uint8_t *bytes = (const uint8_t *)out;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < sizeof(*out); i++) {
        h ^= (uint64_t)bytes[i];
        h *= 1099511628211ULL;
    }
    out->layout_hash = h;
}

static void
llvmir_orc_get_layout_v1(LLVMIRVMLayoutInfo *out)
{
    llvmir_orc_get_layout_versioned(out, LLVMIR_ORC_ABI_VERSION_V1);
}

static void
llvmir_orc_get_layout(LLVMIRVMLayoutInfo *out)
{
    /* LLVMIRVMLayoutInfo (LLVMIRHotState offsets) is unchanged from ABI v2;
     * interface version 3 is advertised via primitiveInfo / abi_version. */
    llvmir_orc_get_layout_versioned(out, LLVMIR_ORC_ABI_VERSION_V2);
}

static int
llvmir_orc_compute_method_key(uintptr_t method_oop, LLVMIRAotMethodKey *out)
{
    return llvmir_aot_compute_key_impl(method_oop, out);
}

static int
llvmir_orc_compute_method_key_v1(uintptr_t method_oop, LLVMIRAotMethodKey *out)
{
    LLVMIRAotMethodKey tmp = { 0 };
    if (!out) return 0;
    if (!llvmir_orc_compute_method_key(method_oop, &tmp)) return 0;
    memcpy(out, &tmp, offsetof(LLVMIRAotMethodKey, lit_hash));
    return 1;
}

static int32_t
llvmir_orc_register_entry(uintptr_t method_oop, uint32_t flags, void *aot_fn,
                          void *jit_e0, uint32_t unit_id, int32_t *out_displaced_slot)
{
    if (out_displaced_slot) {
        *out_displaced_slot = -1;
    }
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!g_aot_htab) return LLVMIR_ORC_ERR_OOM;
    if (!aot_fn) return LLVMIR_ORC_ERR_GENERIC;
    LLVMIRAotMethodKey key;
    if (!llvmir_aot_compute_key_impl(method_oop, &key)) return LLVMIR_ORC_ERR_GENERIC;
    if (g_aot_count >= LLVMIR_AOT_MAX_SLOTS && g_aot_free_count == 0U) {
        return LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
    }

    uint8_t *bc_copy = (uint8_t *)malloc((size_t)key.bc_len);
    if (!bc_copy) return LLVMIR_ORC_ERR_OOM;
    memcpy(bc_copy, key.bc_bytes, (size_t)key.bc_len);

    if ((g_aot_live + g_aot_tomb + 1U) * 2U >= g_aot_htab_size) {
        uint32_t new_size = g_aot_htab_size;
        if ((g_aot_live + 1U) * 2U >= g_aot_htab_size) {
            if (new_size >= (LLVMIR_AOT_MAX_SLOTS * 4U)) {
                free(bc_copy);
                return LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
            }
            new_size *= 2U;
        }
        if (!llvmir_aot_htab_rehash(new_size)) {
            free(bc_copy);
            return LLVMIR_ORC_ERR_OOM;
        }
    }

    int32_t new_slot_idx = -1;
    int32_t alloc_err = LLVMIR_ORC_ERR_GENERIC;
    LLVMIRAotSlot *slot = llvmir_aot_alloc_slot(&new_slot_idx, &alloc_err);
    if (!slot) {
        free(bc_copy);
        return alloc_err ? alloc_err : LLVMIR_ORC_ERR_GENERIC;
    }

    /* If a matching slot is already in g_aot_htab, tombstone it:
     *  - Speculative registration only displaces an existing LIVE speculative slot
     *    with the exact same (hash, header_oop, bc_len, bc_bytes, lit_hash); it never
     *    shadows or displaces a generic non-speculative slot or a different twin-bytecode
     *    speculative slot.
     *  - Non-speculative registration displaces an existing LIVE non-speculative slot
     *    or shadows an existing STATIC slot (restored on retire). */
    int is_spec = ((flags & LLVMIR_AOT_FLAG_SPECULATIVE) != 0U);
    int is_lit_keyed = !is_spec && ((flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U);
    int32_t inherited_static = -1;
    int32_t existing_pos = is_spec
        ? llvmir_aot_htab_find_pos_spec(key.hash, key.header_oop, key.bc_len, key.bc_bytes, key.lit_hash)
        : (is_lit_keyed
            ? llvmir_aot_htab_find_pos_lit(key.hash, key.header_oop, key.bc_len, key.bc_bytes, key.lit_hash)
            : llvmir_aot_htab_find_pos(key.hash, key.header_oop, key.bc_len, key.bc_bytes));
    if (existing_pos >= 0) {
        int32_t old_idx = g_aot_htab[existing_pos];
        LLVMIRAotSlot *old_s = LLVMIR_AOT_SLOT((uint32_t)old_idx);
        g_aot_htab[existing_pos] = -2;
        if (g_aot_live > 0U) g_aot_live--;
        g_aot_tomb++;
        if (old_s->state == LLVMIR_AOT_SLOT_LIVE) {
            if ((old_s->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) == 0U
                && (old_s->e.flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U
                && g_aot_lit_keyed_count > 0U) {
                g_aot_lit_keyed_count--;
            }
            inherited_static = llvmir_aot_get_shadowed_static(old_idx);
            llvmir_aot_set_shadowed_static(old_idx, -1);
            g_orc_last_retired_hash = old_s->e.hash;
            g_orc_retire_gen++;
            old_s->state      = LLVMIR_AOT_SLOT_RETIRED;
            old_s->e.aot_fn   = (void *)(uintptr_t)&llvmir_aot_retired_stub;
            old_s->e.jit_e0   = NULL;
            free((void *)old_s->e.bc_bytes);
            old_s->e.bc_bytes = NULL;
            if (g_aot_live_count > 0U) g_aot_live_count--;
            g_aot_retired_count++;
            if (out_displaced_slot) {
                *out_displaced_slot = old_idx;
            }
        } else if (old_s->state == LLVMIR_AOT_SLOT_STATIC) {
            inherited_static = old_idx;
        }
    }

    slot->e.hash       = key.hash;
    slot->e.header_oop = key.header_oop;
    slot->e.bc_len     = key.bc_len;
    slot->e.flags      = flags;
    slot->e.bc_bytes   = bc_copy;
    slot->e.aot_fn     = aot_fn;
    slot->e.jit_e0     = jit_e0;
    slot->state        = LLVMIR_AOT_SLOT_LIVE;
    slot->unit         = unit_id;
    slot->hits         = 0ULL;
    LLVMIRAotSlotMeta *meta = LLVMIR_AOT_META((uint32_t)new_slot_idx);
    meta->lit_hash       = key.lit_hash;
    meta->compiled_epoch = is_lit_keyed ? g_become_epoch : g_aot_epoch;
    if (is_spec && g_aot_epoch > g_aot_spec_max_epoch) {
        g_aot_spec_max_epoch = g_aot_epoch;
    }
    if (is_lit_keyed) {
        g_aot_lit_keyed_count++;
        if (g_become_epoch > g_aot_lit_keyed_max_become_epoch) {
            g_aot_lit_keyed_max_become_epoch = g_become_epoch;
        }
    }
    llvmir_aot_set_shadowed_static(new_slot_idx, inherited_static);

    llvmir_aot_htab_insert_raw(g_aot_htab, g_aot_htab_mask, g_aot_htab_size, new_slot_idx);
    g_aot_live++;
    g_aot_live_count++;
    llvmir_aot_bloom_add(key.header_oop, key.bc_len, bc_copy[0]);
    if (key.bc_len > g_aot_max_bclen) {
        g_aot_max_bclen = key.bc_len;
    }

    llvmir_aot_flush_vm_caches(0);
    llvmir_aot_observe_eden();
    return new_slot_idx;
}

static int
llvmir_orc_retire_slot(int32_t slot_idx)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!g_aot_htab) return LLVMIR_ORC_ERR_OOM;
    if (slot_idx < 0 || (uint32_t)slot_idx >= g_aot_count) return LLVMIR_ORC_ERR_GENERIC;
    LLVMIRAotSlot *s = LLVMIR_AOT_SLOT((uint32_t)slot_idx);
    if (s->state == LLVMIR_AOT_SLOT_STATIC) {
        return LLVMIR_ORC_ERR_STATIC_SLOT;
    }
    if (s->state == LLVMIR_AOT_SLOT_RETIRED || s->state == LLVMIR_AOT_SLOT_EMPTY) {
        return 0;
    }
    if ((s->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) == 0U
        && (s->e.flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U
        && g_aot_lit_keyed_count > 0U) {
        g_aot_lit_keyed_count--;
    }
    llvmir_aot_htab_remove_slot(slot_idx);
    free((void *)s->e.bc_bytes);
    if (g_aot_live_count > 0U) g_aot_live_count--;
    g_orc_last_retired_hash = s->e.hash;
    g_orc_retire_gen++;
    s->e.bc_bytes = NULL;
    s->e.aot_fn   = (void *)(uintptr_t)&llvmir_aot_retired_stub;
    s->e.jit_e0   = NULL;
    s->state      = LLVMIR_AOT_SLOT_RETIRED;
    g_aot_retired_count++;

    llvmir_aot_restore_shadowed_static(slot_idx);

    if (g_aot_tomb * 4U >= g_aot_htab_size) {
        llvmir_aot_htab_rehash(g_aot_htab_size);
    } else {
        llvmir_aot_bloom_rebuild();
    }
    llvmir_aot_flush_vm_caches(0);
    return 1;
}

static uint32_t llvmir_orc_reclaim_unit_primitives(uint32_t unit_id);

static int32_t
llvmir_orc_retire_unit(uint32_t unit_id)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!g_aot_htab || unit_id == 0U) return 0;
    int32_t retired = 0;
    retired += (int32_t)llvmir_orc_reclaim_unit_primitives(unit_id);
    retired += (int32_t)llvmir_orc_reclaim_unit_generic_dispatchers(unit_id);
    for (uint32_t i = 0; i < g_aot_count; i++) {
        LLVMIRAotSlot *s = LLVMIR_AOT_SLOT(i);
        if (s->state == LLVMIR_AOT_SLOT_LIVE && s->unit == unit_id) {
            if ((s->e.flags & LLVMIR_AOT_FLAG_SPECULATIVE) == 0U
                && (s->e.flags & LLVMIR_AOT_FLAG_LIT_KEYED) != 0U
                && g_aot_lit_keyed_count > 0U) {
                g_aot_lit_keyed_count--;
            }
            llvmir_aot_htab_remove_slot((int32_t)i);
            free((void *)s->e.bc_bytes);
            g_orc_last_retired_hash = s->e.hash;
            g_orc_retire_gen++;
            s->e.bc_bytes = NULL;
            s->e.aot_fn   = (void *)(uintptr_t)&llvmir_aot_retired_stub;
            s->e.jit_e0   = NULL;
            s->state      = LLVMIR_AOT_SLOT_RETIRED;
            if (g_aot_live_count > 0U) g_aot_live_count--;
            g_aot_retired_count++;
            llvmir_aot_restore_shadowed_static((int32_t)i);
            retired++;
        }
    }
    if (retired > 0) {
        if (g_aot_tomb * 4U >= g_aot_htab_size) {
            llvmir_aot_htab_rehash(g_aot_htab_size);
        } else {
            llvmir_aot_bloom_rebuild();
        }
        llvmir_aot_flush_vm_caches(0);
    }
    return retired;
}

static int32_t
llvmir_orc_slot_for_method(uintptr_t method_oop)
{
    return llvmir_aot_lookup_index_ro((Oop)method_oop);
}

static int
llvmir_orc_slot_stats(int32_t slot_idx, LLVMIRAotSlotStats *out)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!out || slot_idx < 0 || (uint32_t)slot_idx >= g_aot_count) return 0;
    const LLVMIRAotSlot *s = LLVMIR_AOT_SLOT((uint32_t)slot_idx);
    out->state      = s->state;
    out->unit_id    = s->unit;
    out->flags      = s->e.flags;
    out->bc_len     = s->e.bc_len;
    out->hits       = s->hits;
    out->hash       = s->e.hash;
    out->header_oop = s->e.header_oop;
    return 1;
}

static void
llvmir_orc_registry_stats(LLVMIRAotRegistryStats *out)
{
    llvmir_aot_observe_eden();
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (!out) return;
    out->static_count  = g_aot_static_count;
    out->live_count    = g_aot_live_count;
    out->retired_count = g_aot_retired_count;
    out->total_slots   = g_aot_count;
    out->htab_size     = g_aot_htab_size;
    out->max_bclen     = g_aot_max_bclen;
    out->aot_epoch     = g_aot_epoch;
    out->total_matches = g_aot_stat_matches;
}

static int
llvmir_orc_set_option(uint32_t key, int64_t val)
{
    if (key == LLVMIR_ORC_OPT_FORCE_BAIL_EVERY_PC) {
        llvmir_aot_force_bail = (val != 0) ? 1 : 0;
        return 1;
    }
    return 0;
}

static uint64_t
llvmir_orc_get_aot_epoch(void)
{
    llvmir_aot_observe_eden();
    return g_aot_epoch;
}

static uint32_t
llvmir_orc_reclaim_unit_slots(uint32_t unit_id)
{
    if (!g_aot_htab_ready) {
        llvmir_aot_init_htab();
    }
    if (unit_id == 0U) return 0U;
    uint32_t needed = 0U;
    for (uint32_t i = 0; i < g_aot_count; i++) {
        const LLVMIRAotSlot *s = LLVMIR_AOT_SLOT(i);
        if (s->state == LLVMIR_AOT_SLOT_RETIRED && s->unit == unit_id) {
            needed++;
        }
    }
    if (needed == 0U || !llvmir_aot_free_list_reserve(needed)) {
        return 0U;
    }
    uint32_t reclaimed = 0U;
    for (uint32_t i = 0; i < g_aot_count; i++) {
        LLVMIRAotSlot *s = LLVMIR_AOT_SLOT(i);
        if (s->state == LLVMIR_AOT_SLOT_RETIRED && s->unit == unit_id) {
            llvmir_aot_free_list_push((int32_t)i);
            s->e.hash       = 0ULL;
            s->e.header_oop = 0ULL;
            s->e.bc_len     = 0U;
            s->e.flags      = 0U;
            s->e.bc_bytes   = NULL;
            s->e.aot_fn     = (void *)(uintptr_t)&llvmir_aot_retired_stub;
            s->e.jit_e0     = NULL;
            s->state        = LLVMIR_AOT_SLOT_EMPTY;
            s->unit         = 0U;
            s->hits         = 0ULL;
            LLVMIR_AOT_META(i)->lit_hash       = 0ULL;
            LLVMIR_AOT_META(i)->compiled_epoch = 0ULL;
            llvmir_aot_set_shadowed_static((int32_t)i, -1);
            if (g_aot_retired_count > 0U) g_aot_retired_count--;
            reclaimed++;
        }
    }
    return reclaimed;
}

/* =========================================================================
 * Phase 3 Wave 3B: Live-Editable Primitive Helpers & Mutable Override Hooks
 * ========================================================================= */
#define LLVMIR_MAX_PRIM_OVERRIDES 128U

typedef struct LLVMIRNumPrimOverride {
    int32_t  prim_idx;
    uint32_t unit_id;
    void   (*override_fn)(void);
    void   (*orig_fn)(void);
} LLVMIRNumPrimOverride;

typedef struct LLVMIRNamedPrimOverride {
    uint32_t unit_id;
    void   (*override_fn)(void);
    void   (*orig_fn)(void);
    char     module_name[64];
    char     prim_name[96];
} LLVMIRNamedPrimOverride;

static LLVMIRNumPrimOverride   g_num_prim_overrides[LLVMIR_MAX_PRIM_OVERRIDES];
static uint32_t                g_num_prim_override_count = 0U;
static LLVMIRNamedPrimOverride g_named_prim_overrides[LLVMIR_MAX_PRIM_OVERRIDES];
static uint32_t                g_named_prim_override_count = 0U;

static void (*llvmir_lookup_named_prim_override(const char *mod_p, int64_t mod_len,
                                                const char *fn_p, int64_t fn_len,
                                                void (*orig)(void)))(void)
{
    if (__builtin_expect(g_named_prim_override_count == 0U, 1)) {
        return NULL;
    }
    if (mod_len <= 0 || mod_len >= 64 || fn_len <= 0 || fn_len >= 96) {
        return NULL;
    }
    for (uint32_t i = 0U; i < g_named_prim_override_count; i++) {
        LLVMIRNamedPrimOverride *e = &g_named_prim_overrides[i];
        if ((int64_t)strlen(e->module_name) == mod_len
            && (int64_t)strlen(e->prim_name) == fn_len
            && memcmp(e->module_name, mod_p, (size_t)mod_len) == 0
            && memcmp(e->prim_name, fn_p, (size_t)fn_len) == 0) {
            if (e->orig_fn == NULL && orig != NULL) {
                e->orig_fn = orig;
            }
            return e->override_fn;
        }
    }
    return NULL;
}

static int64_t
llvmir_prim_arg_count(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return (int64_t)GIV(argumentCount);
}

static Oop
llvmir_prim_stack_value(int64_t offset)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return *(Oop *)(GIV(stackPointer) + (offset * 8));
}

static void
llvmir_prim_pop_then_push(int64_t nItems, Oop oop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    char *nsp = GIV(stackPointer) + ((nItems - 1) * 8);
    *(Oop *)nsp = oop;
    GIV(stackPointer) = nsp;
}

static void
llvmir_prim_fail_for(int64_t errCode)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(primFailCode) = (sqInt)errCode;
}

static Oop
llvmir_prim_true_obj(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return (Oop)GIV(trueObj);
}

static Oop
llvmir_prim_false_obj(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return (Oop)GIV(falseObj);
}

static Oop
llvmir_prim_nil_obj(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return (Oop)GIV(nilObj);
}

static uint8_t *
llvmir_prim_bytes_data(Oop o, int64_t *out_len)
{
    if (!OOP_IS_PTR(o)) return NULL;
    uint32_t h = *(uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return NULL;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_BYTE || fmt >= SPUR_FMT_FIRST_METHOD) return NULL;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)o + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)o - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    if (out_len) *out_len = (int64_t)((ns << 3) - (uint64_t)(fmt & 7U));
    return (uint8_t *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE;
}

static Oop
llvmir_prim_box_double(double val)
{
    return (Oop)floatObjectOf(val);
}

static int
llvmir_orc_register_numbered_primitive(int32_t prim_idx, void *fn, uint32_t unit_id, void **out_orig_fn)
{
    if (out_orig_fn) *out_orig_fn = NULL;
    if (prim_idx <= 0 || prim_idx > MaxPrimitiveIndex || fn == NULL) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    for (uint32_t i = 0U; i < g_num_prim_override_count; i++) {
        if (g_num_prim_overrides[i].prim_idx == prim_idx) {
            g_num_prim_overrides[i].override_fn = (void (*)(void))fn;
            g_num_prim_overrides[i].unit_id     = unit_id;
            if (out_orig_fn) *out_orig_fn = (void *)(uintptr_t)g_num_prim_overrides[i].orig_fn;
            primitiveTable[prim_idx] = (void (*)(void))fn;
            llvmir_aot_flush_vm_caches(1);
            return 1;
        }
    }
    if (g_num_prim_override_count >= LLVMIR_MAX_PRIM_OVERRIDES) {
        return LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
    }
    void (*orig)(void) = primitiveTable[prim_idx];
    LLVMIRNumPrimOverride *e = &g_num_prim_overrides[g_num_prim_override_count++];
    e->prim_idx    = prim_idx;
    e->unit_id     = unit_id;
    e->override_fn = (void (*)(void))fn;
    e->orig_fn     = orig;
    if (out_orig_fn) *out_orig_fn = (void *)(uintptr_t)orig;
    primitiveTable[prim_idx] = (void (*)(void))fn;
    llvmir_aot_flush_vm_caches(1);
    return 1;
}

static int
llvmir_orc_unregister_numbered_primitive(int32_t prim_idx)
{
    if (prim_idx <= 0 || prim_idx > MaxPrimitiveIndex) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    for (uint32_t i = 0U; i < g_num_prim_override_count; i++) {
        if (g_num_prim_overrides[i].prim_idx == prim_idx) {
            primitiveTable[prim_idx] = g_num_prim_overrides[i].orig_fn;
            g_num_prim_override_count--;
            if (i < g_num_prim_override_count) {
                g_num_prim_overrides[i] = g_num_prim_overrides[g_num_prim_override_count];
            }
            llvmir_aot_flush_vm_caches(1);
            return 1;
        }
    }
    return 0;
}

static int
llvmir_orc_register_named_primitive(const char *module_name, const char *prim_name,
                                    void *fn, uint32_t unit_id, void **out_orig_fn)
{
    if (out_orig_fn) *out_orig_fn = NULL;
    if (!module_name || !prim_name || fn == NULL) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    size_t mlen = strlen(module_name);
    size_t plen = strlen(prim_name);
    if (mlen == 0U || mlen >= 64U || plen == 0U || plen >= 96U) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    /* Built-in GenericDispatchVM, MatrixVM, and SimdBulkVM primitives are VM-owned;
     * refuse live named-primitive overrides on these modules. */
    if ((mlen == 17U && memcmp(module_name, "GenericDispatchVM", 17U) == 0)
        || (mlen == 8U && memcmp(module_name, "MatrixVM", 8U) == 0)
        || (mlen == 10U && memcmp(module_name, "SimdBulkVM", 10U) == 0)) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    for (uint32_t i = 0U; i < g_named_prim_override_count; i++) {
        LLVMIRNamedPrimOverride *e = &g_named_prim_overrides[i];
        if (strcmp(e->module_name, module_name) == 0 && strcmp(e->prim_name, prim_name) == 0) {
            e->override_fn = (void (*)(void))fn;
            e->unit_id     = unit_id;
            if (out_orig_fn) *out_orig_fn = (void *)(uintptr_t)e->orig_fn;
            primitiveFlushExternalPrimitives();
            llvmir_aot_flush_vm_caches(1);
            return 1;
        }
    }
    if (g_named_prim_override_count >= LLVMIR_MAX_PRIM_OVERRIDES) {
        return LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
    }
    LLVMIRNamedPrimOverride *e = &g_named_prim_overrides[g_named_prim_override_count++];
    memset(e, 0, sizeof(*e));
    e->unit_id     = unit_id;
    e->override_fn = (void (*)(void))fn;
    e->orig_fn     = NULL;
    memcpy(e->module_name, module_name, mlen + 1U);
    memcpy(e->prim_name, prim_name, plen + 1U);
    primitiveFlushExternalPrimitives();
    llvmir_aot_flush_vm_caches(1);
    return 1;
}

static int
llvmir_orc_unregister_named_primitive(const char *module_name, const char *prim_name)
{
    if (!module_name || !prim_name) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    for (uint32_t i = 0U; i < g_named_prim_override_count; i++) {
        LLVMIRNamedPrimOverride *e = &g_named_prim_overrides[i];
        if (strcmp(e->module_name, module_name) == 0 && strcmp(e->prim_name, prim_name) == 0) {
            g_named_prim_override_count--;
            if (i < g_named_prim_override_count) {
                g_named_prim_overrides[i] = g_named_prim_overrides[g_named_prim_override_count];
            }
            primitiveFlushExternalPrimitives();
            llvmir_aot_flush_vm_caches(1);
            return 1;
        }
    }
    return 0;
}

static uint32_t
llvmir_orc_reclaim_unit_primitives(uint32_t unit_id)
{
    if (unit_id == 0U) return 0U;
    uint32_t removed = 0U;
    int flushed_ext = 0;
    for (uint32_t i = 0U; i < g_num_prim_override_count; ) {
        if (g_num_prim_overrides[i].unit_id == unit_id) {
            primitiveTable[g_num_prim_overrides[i].prim_idx] = g_num_prim_overrides[i].orig_fn;
            g_num_prim_override_count--;
            if (i < g_num_prim_override_count) {
                g_num_prim_overrides[i] = g_num_prim_overrides[g_num_prim_override_count];
            }
            removed++;
        } else {
            i++;
        }
    }
    for (uint32_t i = 0U; i < g_named_prim_override_count; ) {
        if (g_named_prim_overrides[i].unit_id == unit_id) {
            g_named_prim_override_count--;
            if (i < g_named_prim_override_count) {
                g_named_prim_overrides[i] = g_named_prim_overrides[g_named_prim_override_count];
            }
            flushed_ext = 1;
            removed++;
        } else {
            i++;
        }
    }
    if (flushed_ext) {
        primitiveFlushExternalPrimitives();
    }
    if (removed > 0U) {
        llvmir_aot_flush_vm_caches(1);
    }
    return removed;
}

static uint32_t
llvmir_orc_list_primitive_overrides(LLVMIRPrimitiveOverrideInfo *out, uint32_t max_count)
{
    uint32_t total = g_num_prim_override_count + g_named_prim_override_count;
    if (!out || max_count == 0U) {
        return total;
    }
    uint32_t written = 0U;
    for (uint32_t i = 0U; i < g_num_prim_override_count && written < max_count; i++) {
        LLVMIRPrimitiveOverrideInfo *dst = &out[written++];
        memset(dst, 0, sizeof(*dst));
        dst->kind        = LLVMIR_PRIM_OVERRIDE_NUMBERED;
        dst->prim_idx    = g_num_prim_overrides[i].prim_idx;
        dst->unit_id     = g_num_prim_overrides[i].unit_id;
        dst->override_fn = (void *)(uintptr_t)g_num_prim_overrides[i].override_fn;
        dst->orig_fn     = (void *)(uintptr_t)g_num_prim_overrides[i].orig_fn;
    }
    for (uint32_t i = 0U; i < g_named_prim_override_count && written < max_count; i++) {
        LLVMIRPrimitiveOverrideInfo *dst = &out[written++];
        memset(dst, 0, sizeof(*dst));
        dst->kind        = LLVMIR_PRIM_OVERRIDE_NAMED;
        dst->prim_idx    = -1;
        dst->unit_id     = g_named_prim_overrides[i].unit_id;
        dst->override_fn = (void *)(uintptr_t)g_named_prim_overrides[i].override_fn;
        dst->orig_fn     = (void *)(uintptr_t)g_named_prim_overrides[i].orig_fn;
        memcpy(dst->module_name, g_named_prim_overrides[i].module_name, sizeof(dst->module_name));
        memcpy(dst->prim_name, g_named_prim_overrides[i].prim_name, sizeof(dst->prim_name));
    }
    return written;
}

static void
llvmir_orc_unregister_all_primitives(void)
{
    int had_any = (g_num_prim_override_count > 0U || g_named_prim_override_count > 0U);
    int had_named = (g_named_prim_override_count > 0U);
    for (uint32_t i = 0U; i < g_num_prim_override_count; i++) {
        primitiveTable[g_num_prim_overrides[i].prim_idx] = g_num_prim_overrides[i].orig_fn;
    }
    g_num_prim_override_count = 0U;
    g_named_prim_override_count = 0U;
    if (had_named) {
        primitiveFlushExternalPrimitives();
    }
    if (had_any) {
        llvmir_aot_flush_vm_caches(1);
    }
}

/* =========================================================================
 * ORC-Compiled UnifiedFFI Same-Thread Callout Runtime Helpers
 *   - Syncs interpreter frame registers before direct C call so callbacks
 *     (sameThreadCallbackEnter -> ptEnterInterpreterFromCallback:) see exact
 *     GC-safe frame state (including GIV(newMethod) pushed on callback entry).
 *   - Detects frame marriage / divorce / base-frame transitions after C return
 *     and completes the return safely via GIV(framePointer) + llvmir_rt_return.
 * ========================================================================= */
static const LLVMIRHotState *g_ffi_outer_hot_state = NULL;

static void
llvmir_ffi_enter(char *fp, char *sp, char *ip, Oop method_oop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    g_ffi_outer_hot_state   = g_hot_state_synced_ptr;
    GIV(framePointer)       = fp;
    GIV(stackPointer)       = sp;
    GIV(instructionPointer) = ip;
    GIV(method)             = (usqInt)method_oop;
    GIV(newMethod)          = (usqInt)method_oop;
    GIV(primFailCode)       = 0;
}

static int32_t
llvmir_ffi_after_call_ok(char *fp, char *sp)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (__builtin_expect(g_hot_state_synced_ptr != g_ffi_outer_hot_state, 0)) {
        g_hot_state_synced_ptr = NULL;
        return 0;
    }
    if (__builtin_expect(GIV(framePointer) != fp || GIV(stackPointer) != sp, 0)) {
        return 0;
    }
    if (__builtin_expect(*(const uint8_t *)(fp - 22) != 0U || *(char *const *)fp == NULL, 0)) {
        return 0;
    }
    if (__builtin_expect(g_hot_state_synced_gen != g_hot_state_gen
                         || g_hot_state_synced_fgc != GIV(statFullGCs)
                         || g_hot_state_synced_ptr == NULL
                         || g_hot_state_synced_ptr->specialSelectorsOop
                            != (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop)
                                                 + 8 + SpecialSelectors * 8)),
                         0)) {
        return 0;
    }
    return 1;
}

static void
llvmir_ffi_complete_return(LLVMIRHotState *st, Oop ret_val)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    llvmir_sync_hot_state(st);
    llvmir_rt_return(st,
                     GIV(instructionPointer),
                     GIV(stackPointer),
                     GIV(framePointer),
                     (Oop)GIV(method),
                     ret_val,
                     0U);
}

static Oop
llvmir_ffi_current_receiver(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return *(const Oop *)(GIV(framePointer) + FoxIFReceiver);
}

static Oop
llvmir_ffi_oom_signal_nil(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    GIV(primFailCode) = 0;
    GIV(signalLowSpace) = 1;
    forceInterruptCheck();
    return (Oop)GIV(nilObj);
}

static Oop
llvmir_ffi_box_pointer(void *ptr)
{
    sqInt ea = instantiateClassindexableSize(classExternalAddress(), (sqInt)sizeof(void *));
    if (__builtin_expect(!ea, 0)) {
        (void)fullGC();
        ea = instantiateClassindexableSize(classExternalAddress(), (sqInt)sizeof(void *));
        if (__builtin_expect(!ea, 0)) {
            return llvmir_ffi_oom_signal_nil();
        }
    }
    memcpy((char *)(uintptr_t)ea + SPUR_BASE_HEADER_SIZE, &ptr, sizeof(void *));
    return (Oop)ea;
}

static Oop
llvmir_ffi_box_double(double val)
{
    sqInt res = floatObjectOf(val);
    if (__builtin_expect(!res, 0)) {
        (void)fullGC();
        res = floatObjectOf(val);
        if (__builtin_expect(!res, 0)) {
            return llvmir_ffi_oom_signal_nil();
        }
    }
    return (Oop)res;
}

static Oop
llvmir_ffi_box_i64(int64_t val)
{
    sqInt res = signed64BitIntegerFor((sqLong)val);
    if (__builtin_expect(!res, 0)) {
        (void)fullGC();
        res = signed64BitIntegerFor((sqLong)val);
        if (__builtin_expect(!res, 0)) {
            return llvmir_ffi_oom_signal_nil();
        }
    }
    return (Oop)res;
}

static Oop
llvmir_ffi_box_u64(uint64_t val)
{
    sqInt res = positive64BitIntegerFor((usqLong)val);
    if (__builtin_expect(!res, 0)) {
        (void)fullGC();
        res = positive64BitIntegerFor((usqLong)val);
        if (__builtin_expect(!res, 0)) {
            return llvmir_ffi_oom_signal_nil();
        }
    }
    return (Oop)res;
}

static Oop
llvmir_ffi_follow_fwd(Oop o)
{
    for (int hop = 0; hop < 8 && o != 0 && OOP_IS_PTR(o); hop++) {
        uint32_t ci = (*(const uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
        if (ci != SPUR_FWD_PUN) break;
        o = *(const Oop *)((const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    }
    return o;
}

static const LLVMIRNamedSymbol g_orc_vm_symbols[] = {
    { "llvmir_rt_generic",             (void *)(uintptr_t)&llvmir_rt_generic },
    { "llvmir_rt_exec_method",         (void *)(uintptr_t)&llvmir_rt_exec_method },
    { "llvmir_rt_overflow",            (void *)(uintptr_t)&llvmir_rt_overflow },
    { "llvmir_rt_return",              (void *)(uintptr_t)&llvmir_rt_return },
    { "llvmir_rt_arith_mixed",         (void *)(uintptr_t)&llvmir_rt_arith_mixed },
    { "llvmir_rt_float_box",           (void *)(uintptr_t)&llvmir_rt_float_box },
    { "llvmir_rt_marry_this_context",  (void *)(uintptr_t)&llvmir_rt_marry_this_context },
    { "llvmir_rt_marry_for_closure",   (void *)(uintptr_t)&llvmir_rt_marry_for_closure },
    { "llvmir_rt_context_ivar",        (void *)(uintptr_t)&llvmir_rt_context_ivar },
    { "llvmir_rt_aot_events",          (void *)(uintptr_t)&llvmir_rt_aot_events },
    { "llvmir_rt_aot_prim",            (void *)(uintptr_t)&llvmir_rt_aot_prim },
    { "llvmir_rt_aot_send_miss",       (void *)(uintptr_t)&llvmir_rt_aot_send_miss },
    { "llvmir_aot_try_adopt_word_ci",  (void *)(uintptr_t)&llvmir_aot_try_adopt_word_ci },
    { "llvmir_aot_is_bitxor_sel",      (void *)(uintptr_t)&llvmir_aot_is_bitxor_sel },
    { "llvmir_aot_verify_ksel",        (void *)(uintptr_t)&llvmir_aot_verify_ksel },
    { "llvmir_aot_exec_e0",            (void *)(uintptr_t)&llvmir_aot_exec_e0 },
#ifdef LLVM_IR_JIT
    { "llvmir_rt_aot_tierup_jit",      (void *)(uintptr_t)&llvmir_rt_aot_tierup_jit },
#endif
    { "llvmir_aot_retired_stub",       (void *)(uintptr_t)&llvmir_aot_retired_stub },
    { "llvmir_aot_ksel",               (void *)llvmir_aot_ksel },
    { "llvmir_aot_chunks",             (void *)llvmir_aot_chunks },
    { "llvmir_aot_force_bail",         (void *)&llvmir_aot_force_bail },
    /* Live-editable primitive VM helpers */
    { "llvmir_prim_arg_count",         (void *)(uintptr_t)&llvmir_prim_arg_count },
    { "llvmir_prim_stack_value",       (void *)(uintptr_t)&llvmir_prim_stack_value },
    { "llvmir_prim_pop_then_push",     (void *)(uintptr_t)&llvmir_prim_pop_then_push },
    { "llvmir_prim_fail_for",          (void *)(uintptr_t)&llvmir_prim_fail_for },
    { "llvmir_prim_true_obj",          (void *)(uintptr_t)&llvmir_prim_true_obj },
    { "llvmir_prim_false_obj",         (void *)(uintptr_t)&llvmir_prim_false_obj },
    { "llvmir_prim_nil_obj",           (void *)(uintptr_t)&llvmir_prim_nil_obj },
    { "llvmir_prim_bytes_data",        (void *)(uintptr_t)&llvmir_prim_bytes_data },
    { "llvmir_prim_words32_data",      (void *)(uintptr_t)&llvmir_prim_words32_data },
    { "llvmir_prim_words64_data",      (void *)(uintptr_t)&llvmir_prim_words64_data },
    { "llvmir_prim_extract_double",    (void *)(uintptr_t)&llvmir_prim_extract_double },
    { "llvmir_prim_box_double",        (void *)(uintptr_t)&llvmir_prim_box_double },
    /* Single-source SIMD leaf kernels */
    { "llvmir_simd_first_diff_u8",         (void *)(uintptr_t)&llvmir_simd_first_diff_u8 },
    { "llvmir_simd_compare_bytes_collated",(void *)(uintptr_t)&llvmir_simd_compare_bytes_collated },
    { "llvmir_simd_bytes_equal",           (void *)(uintptr_t)&llvmir_simd_bytes_equal },
    { "llvmir_simd_index_of_byte",         (void *)(uintptr_t)&llvmir_simd_index_of_byte },
    { "llvmir_simd_find_first_in_set",     (void *)(uintptr_t)&llvmir_simd_find_first_in_set },
    { "llvmir_simd_find_substring",        (void *)(uintptr_t)&llvmir_simd_find_substring },
    { "llvmir_simd_copy_bytes_fwd",        (void *)(uintptr_t)&llvmir_simd_copy_bytes_fwd },
    { "llvmir_simd_f32_add_array",         (void *)(uintptr_t)&llvmir_simd_f32_add_array },
    { "llvmir_simd_f32_sub_array",         (void *)(uintptr_t)&llvmir_simd_f32_sub_array },
    { "llvmir_simd_f32_mul_array",         (void *)(uintptr_t)&llvmir_simd_f32_mul_array },
    { "llvmir_simd_f32_div_array",         (void *)(uintptr_t)&llvmir_simd_f32_div_array },
    { "llvmir_simd_f32_has_zero",          (void *)(uintptr_t)&llvmir_simd_f32_has_zero },
    { "llvmir_simd_f32_add_scalar",        (void *)(uintptr_t)&llvmir_simd_f32_add_scalar },
    { "llvmir_simd_f32_sub_scalar",        (void *)(uintptr_t)&llvmir_simd_f32_sub_scalar },
    { "llvmir_simd_f32_mul_scalar",        (void *)(uintptr_t)&llvmir_simd_f32_mul_scalar },
    { "llvmir_simd_f32_equal",             (void *)(uintptr_t)&llvmir_simd_f32_equal },
    { "llvmir_simd_f32_hash",              (void *)(uintptr_t)&llvmir_simd_f32_hash },
    { "llvmir_simd_reverse_bytes",         (void *)(uintptr_t)&llvmir_simd_reverse_bytes },
    { "llvmir_simd_masked_copy_tail_u8",   (void *)(uintptr_t)&llvmir_simd_masked_copy_tail_u8 },
    { "llvmir_simd_f32_dot",               (void *)(uintptr_t)&llvmir_simd_f32_dot },
    { "llvmir_simd_f64_add_array",         (void *)(uintptr_t)&llvmir_simd_f64_add_array },
    { "llvmir_simd_f64_dot",               (void *)(uintptr_t)&llvmir_simd_f64_dot },
    /* Single-source @llvm.matrix.* leaf matrix & GEMM kernels */
    { "llvmir_simd_mat2x2_mul_f32",        (void *)(uintptr_t)&llvmir_simd_mat2x2_mul_f32 },
    { "llvmir_simd_mat2x2_mul_f64",        (void *)(uintptr_t)&llvmir_simd_mat2x2_mul_f64 },
    { "llvmir_simd_mat3x3_mul_f32",        (void *)(uintptr_t)&llvmir_simd_mat3x3_mul_f32 },
    { "llvmir_simd_mat3x3_mul_f64",        (void *)(uintptr_t)&llvmir_simd_mat3x3_mul_f64 },
    { "llvmir_simd_mat4x4_mul_f32",        (void *)(uintptr_t)&llvmir_simd_mat4x4_mul_f32 },
    { "llvmir_simd_mat4x4_mul_f64",        (void *)(uintptr_t)&llvmir_simd_mat4x4_mul_f64 },
    { "llvmir_simd_mat4x4_transpose_f32",  (void *)(uintptr_t)&llvmir_simd_mat4x4_transpose_f32 },
    { "llvmir_simd_mat4x4_transpose_f64",  (void *)(uintptr_t)&llvmir_simd_mat4x4_transpose_f64 },
    { "llvmir_simd_mat4x4_vec_mul_f32",    (void *)(uintptr_t)&llvmir_simd_mat4x4_vec_mul_f32 },
    { "llvmir_simd_mat4x4_vec_mul_f64",    (void *)(uintptr_t)&llvmir_simd_mat4x4_vec_mul_f64 },
    { "llvmir_simd_mat_transpose_f32",     (void *)(uintptr_t)&llvmir_simd_mat_transpose_f32 },
    { "llvmir_simd_mat_transpose_f64",     (void *)(uintptr_t)&llvmir_simd_mat_transpose_f64 },
    { "llvmir_simd_gemm_f32",              (void *)(uintptr_t)&llvmir_simd_gemm_f32 },
    { "llvmir_simd_gemm_f64",              (void *)(uintptr_t)&llvmir_simd_gemm_f64 },
    /* Stage 3 BitBlt, Matrix2x3, LargeIntegers & SimdBulkVM leaf kernels */
    { "llvmir_simd_bitblt_fill_u32",       (void *)(uintptr_t)&llvmir_simd_bitblt_fill_u32 },
    { "llvmir_simd_bitblt_copy_u32",       (void *)(uintptr_t)&llvmir_simd_bitblt_copy_u32 },
    { "llvmir_simd_bitblt_blend34_u32",    (void *)(uintptr_t)&llvmir_simd_bitblt_blend34_u32 },
    { "llvmir_simd_m23_transform_point",   (void *)(uintptr_t)&llvmir_simd_m23_transform_point },
    { "llvmir_simd_m23_transform_rect",    (void *)(uintptr_t)&llvmir_simd_m23_transform_rect },
    { "llvmir_simd_m23_compose",           (void *)(uintptr_t)&llvmir_simd_m23_compose },
    { "llvmir_simd_li_cmp_u32",            (void *)(uintptr_t)&llvmir_simd_li_cmp_u32 },
    { "llvmir_simd_li_add_u32",            (void *)(uintptr_t)&llvmir_simd_li_add_u32 },
    { "llvmir_simd_li_sub_u32",            (void *)(uintptr_t)&llvmir_simd_li_sub_u32 },
    { "llvmir_simd_li_mul_u32",            (void *)(uintptr_t)&llvmir_simd_li_mul_u32 },
    { "llvmir_simd_li_bitand_u32",         (void *)(uintptr_t)&llvmir_simd_li_bitand_u32 },
    { "llvmir_simd_li_bitor_u32",          (void *)(uintptr_t)&llvmir_simd_li_bitor_u32 },
    { "llvmir_simd_li_bitxor_u32",         (void *)(uintptr_t)&llvmir_simd_li_bitxor_u32 },
    { "llvmir_simd_u32_sum",               (void *)(uintptr_t)&llvmir_simd_u32_sum },
    { "llvmir_simd_u32_min",               (void *)(uintptr_t)&llvmir_simd_u32_min },
    { "llvmir_simd_u32_max",               (void *)(uintptr_t)&llvmir_simd_u32_max },
    { "llvmir_simd_u32_axpy",              (void *)(uintptr_t)&llvmir_simd_u32_axpy },
    { "llvmir_simd_u32_bitand",            (void *)(uintptr_t)&llvmir_simd_u32_bitand },
    { "llvmir_simd_u32_bitor",             (void *)(uintptr_t)&llvmir_simd_u32_bitor },
    { "llvmir_simd_u32_bitxor",            (void *)(uintptr_t)&llvmir_simd_u32_bitxor },
    { "llvmir_simd_u32_ctpop",             (void *)(uintptr_t)&llvmir_simd_u32_ctpop },
    { "llvmir_simd_u32_hash",              (void *)(uintptr_t)&llvmir_simd_u32_hash },
    { "llvmir_simd_i32_sum",               (void *)(uintptr_t)&llvmir_simd_i32_sum },
    { "llvmir_simd_i32_min",               (void *)(uintptr_t)&llvmir_simd_i32_min },
    { "llvmir_simd_i32_max",               (void *)(uintptr_t)&llvmir_simd_i32_max },
    { "llvmir_simd_i32_axpy",              (void *)(uintptr_t)&llvmir_simd_i32_axpy },
    { "llvmir_simd_f64_sum",               (void *)(uintptr_t)&llvmir_simd_f64_sum },
    { "llvmir_simd_f64_min",               (void *)(uintptr_t)&llvmir_simd_f64_min },
    { "llvmir_simd_f64_max",               (void *)(uintptr_t)&llvmir_simd_f64_max },
    { "llvmir_simd_f64_axpy",              (void *)(uintptr_t)&llvmir_simd_f64_axpy },
    { "llvmir_simd_f64_hash",              (void *)(uintptr_t)&llvmir_simd_f64_hash },
    /* ORC-compiled UnifiedFFI callout runtime helpers */
    { "llvmir_ffi_enter",                  (void *)(uintptr_t)&llvmir_ffi_enter },
    { "llvmir_ffi_after_call_ok",          (void *)(uintptr_t)&llvmir_ffi_after_call_ok },
    { "llvmir_ffi_complete_return",        (void *)(uintptr_t)&llvmir_ffi_complete_return },
    { "llvmir_ffi_current_receiver",       (void *)(uintptr_t)&llvmir_ffi_current_receiver },
    { "llvmir_ffi_box_pointer",            (void *)(uintptr_t)&llvmir_ffi_box_pointer },
    { "llvmir_ffi_box_double",             (void *)(uintptr_t)&llvmir_ffi_box_double },
    { "llvmir_ffi_box_i64",                (void *)(uintptr_t)&llvmir_ffi_box_i64 },
    { "llvmir_ffi_box_u64",                (void *)(uintptr_t)&llvmir_ffi_box_u64 },
    { "llvmir_ffi_follow_fwd",             (void *)(uintptr_t)&llvmir_ffi_follow_fwd }
};

static uint32_t
llvmir_orc_get_hot_methods(LLVMIRHotMethodRecord *out, uint32_t max_count, uint32_t min_score)
{
#ifdef LLVM_IR_JIT
    return llvmir_p2_get_hot_methods(out, max_count, min_score);
#else
    (void)out; (void)max_count; (void)min_score;
    return 0U;
#endif
}

static uint32_t
llvmir_orc_get_pic_profile(uintptr_t method_oop, LLVMIRPicSiteProfile *out,
                           uint32_t max_sites, uint64_t *out_epoch)
{
#ifdef LLVM_IR_JIT
    return llvmir_p2_get_pic_profile(method_oop, out, max_sites, out_epoch);
#else
    if (out_epoch) *out_epoch = g_aot_epoch;
    (void)method_oop; (void)out; (void)max_sites;
    return 0U;
#endif
}

static uint32_t
llvmir_orc_get_pic_profile_v4(uintptr_t method_oop, LLVMIRPicSiteProfileV4 *out,
                              uint32_t max_sites, uint64_t *out_epoch)
{
#ifdef LLVM_IR_JIT
    return llvmir_p2_get_pic_profile_v4(method_oop, out, max_sites, out_epoch);
#else
    if (out_epoch) *out_epoch = g_aot_epoch;
    (void)method_oop; (void)out; (void)max_sites;
    return 0U;
#endif
}

static void
llvmir_orc_reset_telemetry(void)
{
#ifdef LLVM_IR_JIT
    llvmir_p2_telemetry_reset();
#endif
}

static void
llvmir_orc_get_layout_v2(LLVMIRVMLayoutInfo *out)
{
    llvmir_orc_get_layout_versioned(out, LLVMIR_ORC_ABI_VERSION_V2);
}

static const LLVMIRVMOrcInterface g_orc_vm_interface_v1 = {
    LLVMIR_ORC_ABI_VERSION_V1,
    (uint32_t)(sizeof(g_orc_vm_symbols) / sizeof(g_orc_vm_symbols[0])),
    g_orc_vm_symbols,
    llvmir_orc_get_layout_v1,
    llvmir_orc_compute_method_key_v1,
    llvmir_orc_register_entry,
    llvmir_orc_retire_slot,
    llvmir_orc_retire_unit,
    llvmir_orc_slot_for_method,
    llvmir_orc_slot_stats,
    llvmir_orc_registry_stats,
    llvmir_orc_set_option,
    llvmir_orc_get_aot_epoch,
    llvmir_orc_reclaim_unit_slots,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL
};

static const LLVMIRVMOrcInterface g_orc_vm_interface_v2 = {
    LLVMIR_ORC_ABI_VERSION_V2,
    (uint32_t)(sizeof(g_orc_vm_symbols) / sizeof(g_orc_vm_symbols[0])),
    g_orc_vm_symbols,
    llvmir_orc_get_layout_v2,
    llvmir_orc_compute_method_key,
    llvmir_orc_register_entry,
    llvmir_orc_retire_slot,
    llvmir_orc_retire_unit,
    llvmir_orc_slot_for_method,
    llvmir_orc_slot_stats,
    llvmir_orc_registry_stats,
    llvmir_orc_set_option,
    llvmir_orc_get_aot_epoch,
    llvmir_orc_reclaim_unit_slots,
    llvmir_orc_get_hot_methods,
    llvmir_orc_get_pic_profile,
    llvmir_orc_reset_telemetry,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL
};

static const LLVMIRVMOrcInterface g_orc_vm_interface_v3 = {
    LLVMIR_ORC_ABI_VERSION_V3,
    (uint32_t)(sizeof(g_orc_vm_symbols) / sizeof(g_orc_vm_symbols[0])),
    g_orc_vm_symbols,
    llvmir_orc_get_layout,
    llvmir_orc_compute_method_key,
    llvmir_orc_register_entry,
    llvmir_orc_retire_slot,
    llvmir_orc_retire_unit,
    llvmir_orc_slot_for_method,
    llvmir_orc_slot_stats,
    llvmir_orc_registry_stats,
    llvmir_orc_set_option,
    llvmir_orc_get_aot_epoch,
    llvmir_orc_reclaim_unit_slots,
    llvmir_orc_get_hot_methods,
    llvmir_orc_get_pic_profile,
    llvmir_orc_reset_telemetry,
    llvmir_orc_register_numbered_primitive,
    llvmir_orc_unregister_numbered_primitive,
    llvmir_orc_register_named_primitive,
    llvmir_orc_unregister_named_primitive,
    llvmir_orc_reclaim_unit_primitives,
    llvmir_orc_list_primitive_overrides,
    llvmir_orc_unregister_all_primitives,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL
};

static const LLVMIRVMOrcInterface g_orc_vm_interface = {
    LLVMIR_ORC_ABI_VERSION,
    (uint32_t)(sizeof(g_orc_vm_symbols) / sizeof(g_orc_vm_symbols[0])),
    g_orc_vm_symbols,
    llvmir_orc_get_layout,
    llvmir_orc_compute_method_key,
    llvmir_orc_register_entry,
    llvmir_orc_retire_slot,
    llvmir_orc_retire_unit,
    llvmir_orc_slot_for_method,
    llvmir_orc_slot_stats,
    llvmir_orc_registry_stats,
    llvmir_orc_set_option,
    llvmir_orc_get_aot_epoch,
    llvmir_orc_reclaim_unit_slots,
    llvmir_orc_get_hot_methods,
    llvmir_orc_get_pic_profile,
    llvmir_orc_reset_telemetry,
    llvmir_orc_register_numbered_primitive,
    llvmir_orc_unregister_numbered_primitive,
    llvmir_orc_register_named_primitive,
    llvmir_orc_unregister_named_primitive,
    llvmir_orc_reclaim_unit_primitives,
    llvmir_orc_list_primitive_overrides,
    llvmir_orc_unregister_all_primitives,
    llvmir_orc_get_pic_profile_v4,
    llvmir_orc_register_generic_dispatcher,
    llvmir_orc_unregister_generic_dispatcher,
    llvmir_orc_reclaim_unit_generic_dispatchers,
    llvmir_orc_generic_dispatch_stats
};
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("default")))
#endif
const uint32_t llvmir_aot_preserve_most_cold_helpers =
#ifdef LLVM_IR_AOT
    LLVMIR_AOT_COLD_HAS_PRESERVE_MOST;
#else
    0U;
#endif

#if defined(LLVM_IR_AOT) && LLVMIR_AOT_COLD_HAS_PRESERVE_MOST
__attribute__((visibility("default")))
const uint32_t llvmir_aot_abi_preserve_most_v1 = 1U;
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("default")))
#endif
const LLVMIRVMOrcInterface *
llvmir_orc_vm_interface(uint32_t abi_version)
{
#ifdef LLVM_IR_AOT
    if (abi_version == LLVMIR_ORC_ABI_VERSION) {
        if (!g_aot_htab_ready) {
            llvmir_aot_init_htab();
        }
        return &g_orc_vm_interface;
    }
    if (abi_version == LLVMIR_ORC_ABI_VERSION_V3) {
        if (!g_aot_htab_ready) {
            llvmir_aot_init_htab();
        }
        return &g_orc_vm_interface_v3;
    }
    if (abi_version == LLVMIR_ORC_ABI_VERSION_V2) {
        if (!g_aot_htab_ready) {
            llvmir_aot_init_htab();
        }
        return &g_orc_vm_interface_v2;
    }
    if (abi_version == LLVMIR_ORC_ABI_VERSION_V1) {
        if (!g_aot_htab_ready) {
            llvmir_aot_init_htab();
        }
        return &g_orc_vm_interface_v1;
    }
    return NULL;
#else
    (void)abi_version;
    return NULL;
#endif
}
#endif /* !__EMSCRIPTEN__ */

/* =========================================================================
 * Stage 3: Single-Source Auto-Vectorized SIMD Named Primitive Wrappers
 *   Fast-path-or-delegate: strict Spur64 format/bounds/non-forwarded checks
 *   run our leaf LLVM-IR SIMD kernels; any edge case delegates verbatim to
 *   the original plugin function pointer (preserving exact error codes,
 *   accessorDepth forwarder retry, and plugin semantics 100%).
 * ========================================================================= */
static inline int
llvmir_simd_is_pure_bytes(Oop o, const uint8_t **out_ptr, int64_t *out_len)
{
    if (!OOP_IS_PTR(o)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_BYTE || fmt >= SPUR_FMT_FIRST_METHOD) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)o + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)o - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    *out_ptr = (const uint8_t *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE;
    *out_len = (int64_t)((ns << 3) - (uint64_t)(fmt & 7U));
    return 1;
}

static inline int
llvmir_simd_is_pure_words32(Oop o, float **out_ptr, int64_t *out_len)
{
    if (!OOP_IS_PTR(o)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 10U || fmt > 11U) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)o + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)o - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    *out_ptr = (float *)((char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    *out_len = (int64_t)((ns << 1) - (uint64_t)(fmt & 1U));
    return 1;
}

static inline int
llvmir_simd_extract_double(Oop o, double *out_val)
{
    uint32_t tag = (uint32_t)o & 7U;
    if (tag == SPUR_SFLOAT_TAG) {
        *out_val = spur64_sfloat_val(o);
        return 1;
    }
    if (tag == 0U) {
        uint32_t h = *(uint32_t *)(uintptr_t)o;
        if ((h & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_FLOAT_IDX) {
            memcpy(out_val, (const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE, sizeof(double));
            return 1;
        }
    }
    return 0;
}

static void (*g_simd_orig_index_of_ascii)(void) = NULL;
static void (*g_simd_orig_find_first)(void)     = NULL;
static void (*g_simd_orig_find_substring)(void) = NULL;
static void (*g_simd_orig_compare_string)(void) = NULL;
static void (*g_simd_orig_f32_add)(void)        = NULL;
static void (*g_simd_orig_f32_sub)(void)        = NULL;
static void (*g_simd_orig_f32_mul)(void)        = NULL;
static void (*g_simd_orig_f32_div)(void)        = NULL;
static void (*g_simd_orig_f32_add_scalar)(void) = NULL;
static void (*g_simd_orig_f32_sub_scalar)(void) = NULL;
static void (*g_simd_orig_f32_mul_scalar)(void) = NULL;
static void (*g_simd_orig_f32_div_scalar)(void) = NULL;
static void (*g_simd_orig_f32_equal)(void)      = NULL;
static void (*g_simd_orig_f32_hash)(void)       = NULL;

static void
llvmir_simd_prim_index_of_ascii(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 3) {
        char *sp = GIV(stackPointer);
        Oop start_o = *(Oop *)sp;
        Oop str_o   = *(Oop *)(sp + 8);
        Oop ch_o    = *(Oop *)(sp + 16);
        const uint8_t *str_p;
        int64_t str_len;
        if (OOP_IS_SMI(start_o) && OOP_IS_SMI(ch_o)
            && llvmir_simd_is_pure_bytes(str_o, &str_p, &str_len)) {
            int64_t start = SMI_VAL(start_o);
            if (start >= 1) {
                int64_t ch = SMI_VAL(ch_o);
                int64_t res = 0;
                if (ch >= 0 && ch <= 255 && (start - 1) < str_len) {
                    res = llvmir_simd_index_of_byte(str_p, start - 1, str_len, (uint8_t)ch);
                }
                char *nsp = sp + 24;
                *(Oop *)nsp = (Oop)(((uint64_t)res << 3) | 1ULL);
                GIV(stackPointer) = nsp;
                return;
            }
        }
    }
    g_simd_orig_index_of_ascii();
}

static void
llvmir_simd_prim_find_first_in_string(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 3) {
        char *sp = GIV(stackPointer);
        Oop start_o = *(Oop *)sp;
        Oop map_o   = *(Oop *)(sp + 8);
        Oop str_o   = *(Oop *)(sp + 16);
        const uint8_t *str_p, *map_p;
        int64_t str_len, map_len;
        if (OOP_IS_SMI(start_o)
            && llvmir_simd_is_pure_bytes(str_o, &str_p, &str_len)
            && llvmir_simd_is_pure_bytes(map_o, &map_p, &map_len)) {
            int64_t start = SMI_VAL(start_o);
            if (start >= 1) {
                int64_t res = 0;
                if (map_len == 256 && (start - 1) < str_len) {
                    res = llvmir_simd_find_first_in_set(str_p, start - 1, str_len, map_p);
                }
                char *nsp = sp + 24;
                *(Oop *)nsp = (Oop)(((uint64_t)res << 3) | 1ULL);
                GIV(stackPointer) = nsp;
                return;
            }
        }
    }
    g_simd_orig_find_first();
}

static void
llvmir_simd_prim_find_substring(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 4) {
        char *sp = GIV(stackPointer);
        Oop tbl_o   = *(Oop *)sp;
        Oop start_o = *(Oop *)(sp + 8);
        Oop body_o  = *(Oop *)(sp + 16);
        Oop key_o   = *(Oop *)(sp + 24);
        const uint8_t *key_p, *body_p, *tbl_p;
        int64_t key_len, body_len, tbl_len;
        if (OOP_IS_SMI(start_o)
            && llvmir_simd_is_pure_bytes(key_o, &key_p, &key_len)
            && llvmir_simd_is_pure_bytes(body_o, &body_p, &body_len)
            && llvmir_simd_is_pure_bytes(tbl_o, &tbl_p, &tbl_len)
            && tbl_len >= 256) {
            int64_t start0 = SMI_VAL(start_o) - 1;
            if (start0 < 0) start0 = 0;
            int64_t res = llvmir_simd_find_substring(key_p, key_len, body_p, body_len, start0, tbl_p);
            char *nsp = sp + 32;
            *(Oop *)nsp = (Oop)(((uint64_t)res << 3) | 1ULL);
            GIV(stackPointer) = nsp;
            return;
        }
    }
    g_simd_orig_find_substring();
}

static void
llvmir_simd_prim_compare_string(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 3) {
        char *sp = GIV(stackPointer);
        Oop ord_o = *(Oop *)sp;
        Oop s2_o  = *(Oop *)(sp + 8);
        Oop s1_o  = *(Oop *)(sp + 16);
        const uint8_t *s1_p, *s2_p, *ord_p;
        int64_t s1_len, s2_len, ord_len;
        if (llvmir_simd_is_pure_bytes(s1_o, &s1_p, &s1_len)
            && llvmir_simd_is_pure_bytes(s2_o, &s2_p, &s2_len)
            && llvmir_simd_is_pure_bytes(ord_o, &ord_p, &ord_len)
            && ord_len >= 256) {
            int64_t cmp = llvmir_simd_compare_bytes_collated(s1_p, s1_len, s2_p, s2_len, ord_p);
            int64_t res = (cmp < 0) ? 1 : ((cmp > 0) ? 3 : 2);
            char *nsp = sp + 24;
            *(Oop *)nsp = (Oop)(((uint64_t)res << 3) | 1ULL);
            GIV(stackPointer) = nsp;
            return;
        }
    }
    g_simd_orig_compare_string();
}

static void
llvmir_simd_prim_f32_add(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        float *rp, *ap;
        int64_t rlen, alen;
        if (llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)
            && llvmir_simd_is_pure_words32(arg, &ap, &alen)
            && rlen == alen) {
            llvmir_simd_f32_add_array(rp, ap, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_add();
}

static void
llvmir_simd_prim_f32_sub(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        float *rp, *ap;
        int64_t rlen, alen;
        if (llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)
            && llvmir_simd_is_pure_words32(arg, &ap, &alen)
            && rlen == alen) {
            llvmir_simd_f32_sub_array(rp, ap, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_sub();
}

static void
llvmir_simd_prim_f32_mul(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        float *rp, *ap;
        int64_t rlen, alen;
        if (llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)
            && llvmir_simd_is_pure_words32(arg, &ap, &alen)
            && rlen == alen) {
            llvmir_simd_f32_mul_array(rp, ap, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_mul();
}

static void
llvmir_simd_prim_f32_div(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        float *rp, *ap;
        int64_t rlen, alen;
        if (llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)
            && llvmir_simd_is_pure_words32(arg, &ap, &alen)
            && rlen == alen) {
            if (llvmir_simd_f32_has_zero(ap, rlen)) {
                g_simd_orig_f32_div();
                return;
            }
            llvmir_simd_f32_div_array(rp, ap, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_div();
}

static void
llvmir_simd_prim_f32_add_scalar(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        double val;
        float *rp;
        int64_t rlen;
        if (llvmir_simd_extract_double(arg, &val)
            && llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)) {
            llvmir_simd_f32_add_scalar(rp, val, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_add_scalar();
}

static void
llvmir_simd_prim_f32_sub_scalar(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        double val;
        float *rp;
        int64_t rlen;
        if (llvmir_simd_extract_double(arg, &val)
            && llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)) {
            llvmir_simd_f32_sub_scalar(rp, val, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_sub_scalar();
}

static void
llvmir_simd_prim_f32_mul_scalar(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        double val;
        float *rp;
        int64_t rlen;
        if (llvmir_simd_extract_double(arg, &val)
            && llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)) {
            llvmir_simd_f32_mul_scalar(rp, val, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_mul_scalar();
}

static void
llvmir_simd_prim_f32_div_scalar(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        double val;
        float *rp;
        int64_t rlen;
        if (llvmir_simd_extract_double(arg, &val)
            && llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)) {
            double inv = 1.0 / val;
            llvmir_simd_f32_mul_scalar(rp, inv, rlen);
            GIV(stackPointer) = sp + 8;
            return;
        }
    }
    g_simd_orig_f32_div_scalar();
}

static void
llvmir_simd_prim_f32_equal(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop arg  = *(Oop *)sp;
        Oop rcvr = *(Oop *)(sp + 8);
        float *rp, *ap;
        int64_t rlen, alen;
        if (llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)
            && llvmir_simd_is_pure_words32(arg, &ap, &alen)) {
            int eq = (rlen == alen) && llvmir_simd_f32_equal(rp, ap, rlen);
            char *nsp = sp + 8;
            *(Oop *)nsp = eq ? (Oop)GIV(trueObj) : (Oop)GIV(falseObj);
            GIV(stackPointer) = nsp;
            return;
        }
    }
    g_simd_orig_f32_equal();
}

static void
llvmir_simd_prim_f32_hash(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 0) {
        char *sp = GIV(stackPointer);
        Oop rcvr = *(Oop *)sp;
        float *rp;
        int64_t rlen;
        if (llvmir_simd_is_pure_words32(rcvr, &rp, &rlen)) {
            uint32_t h = llvmir_simd_f32_hash((const uint32_t *)rp, rlen);
            *(Oop *)sp = (Oop)(((uint64_t)h << 3) | 1ULL);
            return;
        }
    }
    g_simd_orig_f32_hash();
}

/* =========================================================================
 * Multi-Page StackPage Slicing, Raw Multi-Shot & Fast call/cc Primitives (DelimccVM)
 *   - primitiveCaptureStackSlice: (aContext, promptObj, delimitMethodObj, includeDelim, outPair)
 *       Multi-page O(1) page-chain relinking across up to 64 StackPages / 4096 frames.
 *   - primitiveResumeOneShotSlice: (topCtx, returnValue)
 *       O(1) multi-page base-frame stitch + StackPage switch directly into topSlicePage.
 *   - primitiveDivorceStackSlice: (topCtx)
 *       Divorces every StackPage along the slice chain into heap Contexts.
 *   - primitiveIsStackSliceMarried: (topCtx)
 *       O(1) check whether a Context still lives on a detached StackPage.
 *   - primitiveSnapshotAndResumeSlice: (topCtx, templateClass, returnValue)
 *       Snapshots plain live StackPage slice into a new templateClass({ oopsArray . metaBytes })
 *       stored directly in PartialContinuation's template slot and resumes topSlicePage for shot 1.
 *   - primitiveResumeRawSlice: (oopsArray, metaBytes, returnValue)
 *       Unpacks { oopsArray . metaBytes } directly onto fresh StackPages without heap Contexts.
 *   - primitiveCallCCClassifyAndFindPrompt: (aBlock, promptObj, delimitMethodObj)
 *       Single-pass SistaV1 bytecode + multi-page prompt/handler/eligibility bitmask classifier.
 *   - primitiveCaptureCallCCRawSlice: (promptObj, delimitMethodObj, outPair)
 *       Zero-marriage raw StackPage snapshot [callccCallerFP .. delimFP] sharing temp vectors.
 *   - primitiveReenterCallCCRawSlice: (oopsArray, metaBytes, promptObj, delimitMethodObj, returnValue)
 *       Aborts to current prompt's caller and unpacks escaped call/cc raw slice directly.
 * ========================================================================= */
#define LLVMIR_DELIMCC_MAX_PAGES      64
#define LLVMIR_DELIMCC_MAX_SLICE_FRMS 4096
#define LLVMIR_DELIMCC_MAX_RAW_FRAMES 2048

typedef struct {
    char    *fp;
    char    *hotSP;
    char    *resumeIP;
    uint32_t flags32;
    uint32_t numArgs;
    uint32_t numBelow;
    uint32_t ipOffset;
    uint8_t  allowMarried;
} LLVMIRDelimccRawFrameDesc;

typedef struct {
    StackPage *pages[LLVMIR_DELIMCC_MAX_PAGES];
    char      *lowFP[LLVMIR_DELIMCC_MAX_PAGES];
    char      *highFP[LLVMIR_DELIMCC_MAX_PAGES];
    int        numPages;
    Oop        selfContOop;
    Oop        plainMemo[32];
} LLVMIRDelimccSliceBounds;

static LLVMIRDelimccRawFrameDesc g_delimcc_raw_desc[LLVMIR_DELIMCC_MAX_RAW_FRAMES];
static uint32_t g_delimcc_raw_oop_offs[LLVMIR_DELIMCC_MAX_RAW_FRAMES];
static uint32_t g_delimcc_clean_ci  = 0U;
static uint32_t g_delimcc_const_ci  = 0U;
static uint64_t g_delimcc_clean_ep  = 0ULL;

static inline Oop
llvmir_delimcc_follow_fwd(Oop o)
{
    for (int hop = 0; hop < 8 && o != 0 && OOP_IS_PTR(o); hop++) {
        uint32_t ci = (*(const uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
        if (ci != SPUR_FWD_PUN) break;
        o = *(const Oop *)((const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    }
    return o;
}

static inline int
llvmir_delimcc_is_ctx_oop(Oop o)
{
    if (o == 0 || !OOP_IS_PTR(o)) return 0;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    return (h & SPUR_CLASS_INDEX_MASK) == ClassMethodContextCompactIndex;
}

static inline int
llvmir_delimcc_is_married_ctx(Oop o)
{
    if (o == 0 || !OOP_IS_PTR(o)) return 0;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    if ((h & SPUR_CLASS_INDEX_MASK) != ClassMethodContextCompactIndex) return 0;
    Oop sender = *(const Oop *)((const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    if ((sender & 1ULL) == 0ULL) return 0;
    return !isWidowedContext((sqInt)o);
}

static inline int
llvmir_delimcc_eden_has_headroom(size_t needed_bytes)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return (usqInt)GIV(freeStart) + (usqInt)needed_bytes <= (usqInt)((eden()).limit);
}

/* Reject mirror-primitive invocations (Context>>#tryNamedPrimitiveIn:for:withArgs: prim 218 / 118)
 * so debugger single-stepping and Context>>#runSimulated: simulate the Smalltalk fallback on the
 * target Context instead of inspecting or switching the debugger's own StackPage! */
static inline int
llvmir_delimcc_is_direct_prim_call(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nm = (Oop)GIV(newMethod);
    if (nm == 0 || !OOP_IS_PTR(nm)) return 0;
    uint32_t hdr0 = *(const uint32_t *)(uintptr_t)nm;
    uint32_t fmt = (hdr0 >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 24U || fmt > 31U) return 0;
    Oop mhOop = *(const Oop *)((const char *)(uintptr_t)nm + SPUR_BASE_HEADER_SIZE);
    if (!OOP_IS_SMI(mhOop)) return 0;
    int64_t hval = SMI_VAL(mhOop);
    if ((hval & 0x10000LL) == 0LL) return 0;
    uint32_t nlits = (uint32_t)(hval & 0x7FFFLL);
    const uint8_t *bc = (const uint8_t *)((const char *)(uintptr_t)nm + SPUR_BASE_HEADER_SIZE + ((size_t)(nlits + 1U) * 8U));
    if (bc[0] != 248U) return 0;
    uint32_t primIdx = (uint32_t)bc[1] | ((uint32_t)bc[2] << 8);
    return primIdx == 117U;
}

/* Returns: 0 = neither, 1 = CleanBlockClosure, 2 = ConstantBlockClosure subclass */
static __attribute__((noinline)) int
llvmir_delimcc_closure_kind_uncached(uint32_t ci)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (ci <= SPUR_FWD_PUN || ci >= 0x400000U || !GIV(nilObj)) return 0;
    Oop cur = llvmir_delimcc_follow_fwd((Oop)classOrNilAtIndex((sqInt)ci));
    int isConst = 0;
    for (int hop = 0; hop < 6 && cur != 0 && OOP_IS_PTR(cur) && cur != (Oop)GIV(nilObj); hop++) {
        uint32_t ch = *(const uint32_t *)(uintptr_t)cur;
        uint32_t cfmt = (ch >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (cfmt > 5U) return 0;
        uint64_t cns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)cur + 7U);
        if (cns == 255ULL) {
            cns = (*(const uint64_t *)((const char *)(uintptr_t)cur - 8U)) & 0x00FFFFFFFFFFFFFFULL;
        }
        if (cns <= (uint64_t)GIV(classNameIndex)) return 0;
        Oop name_sym = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)cur + 8U + (size_t)GIV(classNameIndex) * 8U));
        if (llvmir_aot_sym_eq(name_sym, "ConstantBlockClosure", 20U)) {
            isConst = 1;
        } else if (llvmir_aot_sym_eq(name_sym, "CleanBlockClosure", 17U)) {
            if (g_delimcc_clean_ep != g_become_epoch) {
                g_delimcc_clean_ci = 0U;
                g_delimcc_const_ci = 0U;
                g_delimcc_clean_ep = g_become_epoch;
            }
            if (isConst) {
                g_delimcc_const_ci = ci;
                return 2;
            }
            g_delimcc_clean_ci = ci;
            return 1;
        }
        cur = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)cur + 8U));
    }
    return 0;
}

static inline int
llvmir_delimcc_closure_kind(uint32_t ci)
{
    if (g_clean_closure_ci != 0U && ci == g_clean_closure_ci) return 1;
    if (g_delimcc_clean_ep == g_become_epoch) {
        if (g_delimcc_clean_ci != 0U && ci == g_delimcc_clean_ci) return 1;
        if (g_delimcc_const_ci != 0U && ci == g_delimcc_const_ci) return 2;
    }
    return llvmir_delimcc_closure_kind_uncached(ci);
}

static inline int
llvmir_delimcc_method_is_unwind_or_handler(Oop methodObj)
{
    methodObj = llvmir_delimcc_follow_fwd(methodObj);
    if (methodObj == 0 || !OOP_IS_PTR(methodObj)) return 1;
    Oop hdr = *(const Oop *)((const char *)(uintptr_t)methodObj + SPUR_BASE_HEADER_SIZE);
    if (!OOP_IS_SMI(hdr)) return 1;
    int64_t hval = SMI_VAL(hdr);
    if ((hval & 0x10000LL) == 0LL) return 0;
    uint32_t nlits = (uint32_t)(hval & 0x7FFFLL);
    const uint8_t *bc = (const uint8_t *)((const char *)(uintptr_t)methodObj + SPUR_BASE_HEADER_SIZE + ((size_t)(nlits + 1U) * 8U));
    if (bc[0] == 248U) {
        uint32_t primIdx = (uint32_t)bc[1] | ((uint32_t)bc[2] << 8);
        if (primIdx == 198U || primIdx == 199U) {
            return 1;
        }
    }
    return 0;
}

static inline int
llvmir_delimcc_method_selector_is_delimit(Oop codeOop)
{
    for (int hop = 0; hop < 4; hop++) {
        codeOop = llvmir_delimcc_follow_fwd(codeOop);
        if (codeOop == 0 || !OOP_IS_PTR(codeOop)) return 0;
        uint32_t fmt = ((*(const uint32_t *)(uintptr_t)codeOop) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (fmt < 24U || fmt > 31U) return 0;
        Oop mhOop = *(const Oop *)((const char *)(uintptr_t)codeOop + SPUR_BASE_HEADER_SIZE);
        if (!OOP_IS_SMI(mhOop)) return 0;
        uint32_t nlits = (uint32_t)(SMI_VAL(mhOop) & 0x7FFFLL);
        if (nlits < 2U) return 0;
        Oop ult = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)codeOop + 16U + (size_t)(nlits - 1U) * 8U));
        if (ult != 0 && OOP_IS_PTR(ult)) {
            uint32_t ufmt = ((*(const uint32_t *)(uintptr_t)ult) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
            if (ufmt >= 24U && ufmt <= 31U) {
                codeOop = ult;
                continue;
            }
        }
        Oop pen = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)codeOop + 16U + (size_t)(nlits - 2U) * 8U));
        if (llvmir_aot_sym_eq(pen, "delimit:", 8U)) return 1;
        if (pen != 0 && OOP_IS_PTR(pen)) {
            uint32_t pfmt = ((*(const uint32_t *)(uintptr_t)pen) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
            if (pfmt <= 5U && numSlotsOf((sqInt)pen) >= 2) {
                Oop sel = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)pen + 16U));
                if (llvmir_aot_sym_eq(sel, "delimit:", 8U)) return 1;
            }
        }
        return 0;
    }
    return 0;
}

static inline int
llvmir_delimcc_is_delimiter_frame(Oop rcvrOop, Oop mOop, Oop promptOop, Oop delimitMethOop)
{
    if (llvmir_delimcc_follow_fwd(rcvrOop) != promptOop) return 0;
    mOop = llvmir_delimcc_follow_fwd(mOop);
    if (mOop == delimitMethOop) return 1;
    return llvmir_delimcc_method_selector_is_delimit(mOop);
}

static int
llvmir_delimcc_code_bounds(Oop codeOop, const uint8_t **out_base, size_t *out_start, size_t *out_end, uint32_t *out_nlits)
{
    if (codeOop == 0 || !OOP_IS_PTR(codeOop)) return 0;
    uint32_t hdr0 = *(const uint32_t *)(uintptr_t)codeOop;
    uint32_t fmt = (hdr0 >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 24U || fmt > 31U) return 0;
    Oop mhOop = *(const Oop *)((const char *)(uintptr_t)codeOop + SPUR_BASE_HEADER_SIZE);
    if (!OOP_IS_SMI(mhOop)) return 0;
    int64_t hval = SMI_VAL(mhOop);
    uint32_t nlits = (uint32_t)(hval & 0x7FFFLL);
    size_t bcStart = 8U + (size_t)(nlits + 1U) * 8U;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)codeOop + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)codeOop - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    size_t maxEndBytes = 8U + (size_t)(ns * 8ULL) - (size_t)(fmt & 7U);
    if (bcStart >= maxEndBytes) return 0;
    const uint8_t *base = (const uint8_t *)(uintptr_t)codeOop;
    if ((hval & 0x10000LL) != 0LL) {
        if (bcStart + 3U > maxEndBytes) return 0;
        if (base[bcStart] == 248U) {
            uint32_t primIdx = (uint32_t)base[bcStart + 1U] | ((uint32_t)base[bcStart + 2U] << 8);
            if (primIdx == 198U || primIdx == 199U) return 0;
            bcStart += 3U;
        }
    }
    /* Cogit-style SistaV1 endPC discovery: stops cleanly before any CompiledMethod source-pointer trailer */
    size_t latest_cont = bcStart;
    size_t endBytes = 0U;
    int32_t extB = 0;
    for (size_t pos = bcStart; pos < maxEndBytes; ) {
        uint8_t op = base[pos];
        size_t step = (op < 224U) ? 1U : ((op < 248U) ? 2U : 3U);
        if (pos + step > maxEndBytes) return 0;
        if (op == 224U) {
            pos += 2U;
            continue;
        }
        if (op == 225U) {
            uint8_t b1 = base[pos + 1U];
            extB = (extB == 0 && b1 >= 128U) ? ((int32_t)b1 - 256) : ((extB << 8) | (int32_t)b1);
            pos += 2U;
            continue;
        }
        int32_t curExtB = extB;
        extB = 0;
        if (op >= 88U && op <= 94U && pos >= latest_cont) {
            endBytes = pos + 1U;
            break;
        }
        if (op >= 176U && op <= 199U) {
            size_t tgt = pos + 1U + (size_t)(op & 7U) + 1U;
            if (tgt >= maxEndBytes) return 0;
            if (tgt > latest_cont) latest_cont = tgt;
        } else if (op >= 237U && op <= 239U) {
            int32_t dist = (int32_t)base[pos + 1U] + (curExtB << 8);
            ptrdiff_t tgt = (ptrdiff_t)(pos + 2U) + (ptrdiff_t)dist;
            if (tgt < (ptrdiff_t)bcStart || (size_t)tgt >= maxEndBytes) return 0;
            if ((size_t)tgt > latest_cont) latest_cont = (size_t)tgt;
        }
        pos += step;
    }
    if (endBytes == 0U) return 0;
    *out_base  = base;
    *out_start = bcStart;
    *out_end   = endBytes;
    *out_nlits = nlits;
    return 1;
}

static int
llvmir_delimcc_code_scan_raw_flags_rec(Oop codeOop, int depth, int *out_has_temp_vec, int *out_has_nlr_or_tc)
{
    if (depth > 4) {
        *out_has_nlr_or_tc = 1;
        return 1;
    }
    const uint8_t *base = NULL;
    size_t pos = 0U, endBytes = 0U;
    uint32_t nlits = 0U;
    if (!llvmir_delimcc_code_bounds(codeOop, &base, &pos, &endBytes, &nlits)) {
        return 0;
    }
    uint32_t extA = 0U;
    while (pos < endBytes) {
        uint8_t op = base[pos];
        size_t step = (op < 224U) ? 1U : ((op < 248U) ? 2U : 3U);
        if (pos + step > endBytes) return 0;
        if (op == 224U) {
            extA = (extA << 8) | (uint32_t)base[pos + 1U];
            pos += 2U;
            continue;
        }
        if (op == 225U) {
            pos += 2U;
            continue;
        }
        uint32_t curExtA = extA;
        extA = 0U;
        if (op == 82U) {
            *out_has_nlr_or_tc = 1;
        } else if (depth > 0 && op >= 88U && op <= 92U) {
            /* Nested CompiledBlock contains a non-local method return ^ */
            *out_has_nlr_or_tc = 1;
        } else if (depth == 0 && op == 231U && (base[pos + 1U] & 0x80U) == 0U) {
            *out_has_temp_vec = 1;
        } else if (op == 249U) {
            uint32_t litIdx = (uint32_t)base[pos + 1U] + (curExtA << 8);
            if (litIdx >= nlits) {
                *out_has_nlr_or_tc = 1;
            } else {
                Oop subCB = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)codeOop + 16U + (size_t)litIdx * 8U));
                int dummy_tv = 0;
                if (!llvmir_delimcc_code_scan_raw_flags_rec(subCB, depth + 1, &dummy_tv, out_has_nlr_or_tc)) {
                    *out_has_nlr_or_tc = 1;
                }
            }
        }
        pos += step;
    }
    return 1;
}

static inline int
llvmir_delimcc_code_scan_raw_flags(Oop codeOop, int *out_has_temp_vec, int *out_has_nlr_or_tc)
{
    *out_has_temp_vec  = 0;
    *out_has_nlr_or_tc = 0;
    return llvmir_delimcc_code_scan_raw_flags_rec(codeOop, 0, out_has_temp_vec, out_has_nlr_or_tc);
}

static inline int
llvmir_delimcc_fp_in_bounds(char *cfp, const LLVMIRDelimccSliceBounds *b)
{
    StackPage *pg = stackPageFor(cfp);
    if (!pg) return 0;
    for (int i = 0; i < b->numPages; i++) {
        if (b->pages[i] == pg) {
            return (cfp >= b->lowFP[i] && cfp <= b->highFP[i]);
        }
    }
    return 0;
}

/* Returns 1 iff outerCtx (or any enclosing lexical Context along closure->outerContext, Rule R9)
 * belongs to one of the frames in the slice `b`. Returns 0 when outerCtx is nil or strictly
 * outside/below the slice (e.g. a block created before #reset, which DelimccSliceCopier shares). */
static int
llvmir_delimcc_closure_outer_in_slice(Oop outerCtx, const LLVMIRDelimccSliceBounds *b)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop ctx = llvmir_delimcc_follow_fwd(outerCtx);
    if (ctx == 0 || ctx == (Oop)GIV(nilObj)) return 0;
    for (int hop = 0; hop < 16; hop++) {
        if (ctx == 0 || ctx == (Oop)GIV(nilObj)) return 0;
        if (!llvmir_delimcc_is_ctx_oop(ctx)) return 1;
        if (llvmir_delimcc_is_married_ctx(ctx)) {
            char *cfp = (char *)(uintptr_t)((*(const Oop *)((const char *)(uintptr_t)ctx + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
            if (llvmir_delimcc_fp_in_bounds(cfp, b)) {
                return 1;
            }
        }
        Oop clos = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)ctx + 8U + (size_t)ClosureIndex * 8U));
        if (clos == 0 || clos == (Oop)GIV(nilObj) || !OOP_IS_PTR(clos)) {
            return 0;
        }
        if (((*(const uint32_t *)(uintptr_t)clos) & SPUR_CLASS_INDEX_MASK) != ClassFullBlockClosureCompactIndex
            || numSlotsOf((sqInt)clos) < 4) {
            return 0;
        }
        ctx = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)clos + 8U));
    }
    return 1;
}

static int
llvmir_delimcc_slot_is_plain_rec(Oop rawOop, LLVMIRDelimccSliceBounds *bounds,
                                 Oop *ancestors, int depth)
{
    Oop o = llvmir_delimcc_follow_fwd(rawOop);
    if (o == 0 || !OOP_IS_PTR(o) || o == bounds->selfContOop) return 1;
    uint32_t mslot = (uint32_t)(((uintptr_t)o >> 4) & 31U);
    if (bounds->plainMemo[mslot] == o) return 1;
    for (int a = 0; a < depth; a++) {
        if (ancestors[a] == o) return 1; /* Coinductive cycle (e.g. self-recursive closure <-> tempVector) */
    }
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci == ClassMethodContextCompactIndex) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)o + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)o - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    if (ci == ClassFullBlockClosureCompactIndex) {
        if (ns < 4ULL || ns > 36ULL || depth >= 8) return 0;
        Oop outer = *(const Oop *)((const char *)(uintptr_t)o + 8U);
        if (llvmir_delimcc_closure_outer_in_slice(outer, bounds)) {
            Oop cb = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)o + 16U));
            if (cb == 0 || !OOP_IS_PTR(cb)) return 0;
            Oop cbmh = *(const Oop *)((const char *)(uintptr_t)cb + SPUR_BASE_HEADER_SIZE);
            if (!OOP_IS_SMI(cbmh) || (SMI_VAL(cbmh) & 0x10000LL) != 0LL) return 0;
            int dummy_tv = 0, sub_nlr_tc = 0;
            if (!llvmir_delimcc_code_scan_raw_flags_rec(cb, 1, &dummy_tv, &sub_nlr_tc) || sub_nlr_tc != 0) {
                return 0;
            }
        }
        ancestors[depth] = o;
        for (uint64_t s = 3ULL; s < ns; s++) {
            Oop sub = *(const Oop *)((const char *)(uintptr_t)o + 8U + (size_t)s * 8U);
            if (!llvmir_delimcc_slot_is_plain_rec(sub, bounds, ancestors, depth + 1)) return 0;
        }
        if (depth == 0) bounds->plainMemo[mslot] = o;
        return 1;
    }
    if (ci == ClassArrayCompactIndex) {
        if (depth >= 8) return 0;
        if (ns <= 64ULL) {
            ancestors[depth] = o;
            for (uint64_t s = 0ULL; s < ns; s++) {
                Oop sub = *(const Oop *)((const char *)(uintptr_t)o + 8U + (size_t)s * 8U);
                if (!llvmir_delimcc_slot_is_plain_rec(sub, bounds, ancestors, depth + 1)) return 0;
            }
        }
        if (depth == 0) bounds->plainMemo[mslot] = o;
        return 1;
    }
    if (fmt == 1U && ns >= 1ULL && ns <= 32ULL) {
        /* Reject Exception (or any fixed-pointer object) holding a Context in this slice (Rule R4) */
        for (uint64_t s = 0ULL; s < ns; s++) {
            Oop fld = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)o + 8U + (size_t)s * 8U));
            if (fld != 0 && OOP_IS_PTR(fld)
                && ((*(const uint32_t *)(uintptr_t)fld) & SPUR_CLASS_INDEX_MASK) == ClassMethodContextCompactIndex
                && llvmir_delimcc_closure_outer_in_slice(fld, bounds)) {
                return 0;
            }
        }
    }
    if (depth == 0) bounds->plainMemo[mslot] = o;
    return 1;
}

static inline int
llvmir_delimcc_slot_is_plain(Oop rawOop, LLVMIRDelimccSliceBounds *bounds)
{
    Oop ancestors[8];
    return llvmir_delimcc_slot_is_plain_rec(rawOop, bounds, ancestors, 0);
}

static int
llvmir_delimcc_check_and_describe_raw_frame(char *fp, char *hotSP, char *resumeIP,
                                            int allow_married_boundary, int allow_temp_vectors,
                                            LLVMIRDelimccSliceBounds *bounds,
                                            LLVMIRDelimccRawFrameDesc *out_desc)
{
    Oop methodOop = llvmir_delimcc_follow_fwd(*(Oop *)(fp + FoxMethod));
    if (llvmir_delimcc_method_is_unwind_or_handler(methodOop)) {
        return 0;
    }
    int has_tv = 0, has_tc = 0;
    if (!llvmir_delimcc_code_scan_raw_flags(methodOop, &has_tv, &has_tc)) {
        return 0;
    }
    if (has_tc) {
        return 0;
    }
    if (!allow_temp_vectors && has_tv) {
        return 0;
    }
    uint32_t rawFlags = *(const uint32_t *)(fp + FoxIFrameFlags);
    uint32_t flags32  = rawFlags & ~0x00FF0000U;
    uint32_t numArgs  = (flags32 >> 8) & 0xFFU;
    if (numArgs > 15U) return 0;

    ptrdiff_t belowBytes = (fp + FoxIFReceiver) - hotSP;
    if (belowBytes < 0 || (belowBytes & 7) != 0) return 0;
    uint32_t numBelow = (uint32_t)(belowBytes >> 3);
    if (numBelow > 64U) return 0;

    ptrdiff_t ipDiff = resumeIP - (char *)(uintptr_t)methodOop;
    if (ipDiff < 15 || ipDiff >= 65536) return 0;

    Oop rcvrOop = *(Oop *)(fp + FoxIFReceiver);
    if (!llvmir_delimcc_slot_is_plain(rcvrOop, bounds)) return 0;

    int64_t rcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)numArgs * 8);
    Oop stackedOop = *(Oop *)(fp + rcvrOff);
    if (!llvmir_delimcc_slot_is_plain(stackedOop, bounds)) return 0;

    for (uint32_t j = 0U; j < numArgs; j++) {
        Oop argOop = *(Oop *)(fp + 16 + (int64_t)(numArgs - 1U - j) * 8);
        if (!llvmir_delimcc_slot_is_plain(argOop, bounds)) return 0;
    }
    for (uint32_t j = 0U; j < numBelow; j++) {
        Oop subOop = *(Oop *)(fp - 40 - (int64_t)j * 8);
        if (!llvmir_delimcc_slot_is_plain(subOop, bounds)) return 0;
    }

    if (out_desc) {
        out_desc->fp           = fp;
        out_desc->hotSP        = hotSP;
        out_desc->resumeIP     = resumeIP;
        out_desc->flags32      = flags32;
        out_desc->numArgs      = numArgs;
        out_desc->numBelow     = numBelow;
        out_desc->ipOffset     = (uint32_t)ipDiff;
        out_desc->allowMarried = (uint8_t)allow_married_boundary;
    }
    return 1;
}

static void
llvmir_delimcc_pack_raw_frames(uint32_t nframes, Oop oopsOop, Oop metaOop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop *oopsDst = (Oop *)((char *)(uintptr_t)oopsOop + SPUR_BASE_HEADER_SIZE);
    uint32_t *metaDst = (uint32_t *)((char *)(uintptr_t)metaOop + SPUR_BASE_HEADER_SIZE);
    int oopsInOld = (((oopsOop & GIV(memoryMap)->spaceMaskToUse) == GIV(memoryMap)->oldSpaceMask)
                     || ((usqInt)oopsOop >= 0x20000000000ULL));
    int sawYoungVal = 0;
    uint32_t idx = 0U;
    for (uint32_t k = 0U; k < nframes; k++) {
        const LLVMIRDelimccRawFrameDesc *d = &g_delimcc_raw_desc[k];
        char *fp = d->fp;
        uint32_t numArgs  = d->numArgs;
        uint32_t numBelow = d->numBelow;
        int64_t rcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)numArgs * 8);

        metaDst[k * 4U + 0U] = d->flags32;
        metaDst[k * 4U + 1U] = numArgs;
        metaDst[k * 4U + 2U] = numBelow;
        metaDst[k * 4U + 3U] = d->ipOffset;

        Oop mOop = llvmir_delimcc_follow_fwd(*(Oop *)(fp + FoxMethod));
        Oop rOop = llvmir_delimcc_follow_fwd(*(Oop *)(fp + FoxIFReceiver));
        Oop sOop = llvmir_delimcc_follow_fwd(*(Oop *)(fp + rcvrOff));
        oopsDst[idx++] = mOop;
        oopsDst[idx++] = rOop;
        oopsDst[idx++] = sOop;
        if (oopsInOld && !sawYoungVal) {
            if ((OOP_IS_PTR(mOop) && (usqInt)mOop >= GIV(memoryMap)->newSpaceStart && (usqInt)mOop < GIV(memoryMap)->newSpaceEnd)
                || (OOP_IS_PTR(rOop) && (usqInt)rOop >= GIV(memoryMap)->newSpaceStart && (usqInt)rOop < GIV(memoryMap)->newSpaceEnd)
                || (OOP_IS_PTR(sOop) && (usqInt)sOop >= GIV(memoryMap)->newSpaceStart && (usqInt)sOop < GIV(memoryMap)->newSpaceEnd)) {
                sawYoungVal = 1;
            }
        }
        for (uint32_t j = 0U; j < numArgs; j++) {
            Oop aOop = llvmir_delimcc_follow_fwd(*(Oop *)(fp + 16 + (int64_t)(numArgs - 1U - j) * 8));
            oopsDst[idx++] = aOop;
            if (oopsInOld && !sawYoungVal && OOP_IS_PTR(aOop)
                && (usqInt)aOop >= GIV(memoryMap)->newSpaceStart && (usqInt)aOop < GIV(memoryMap)->newSpaceEnd) {
                sawYoungVal = 1;
            }
        }
        for (uint32_t j = 0U; j < numBelow; j++) {
            Oop bOop = llvmir_delimcc_follow_fwd(*(Oop *)(fp - 40 - (int64_t)j * 8));
            oopsDst[idx++] = bOop;
            if (oopsInOld && !sawYoungVal && OOP_IS_PTR(bOop)
                && (usqInt)bOop >= GIV(memoryMap)->newSpaceStart && (usqInt)bOop < GIV(memoryMap)->newSpaceEnd) {
                sawYoungVal = 1;
            }
        }
    }
    if (oopsInOld && sawYoungVal) {
        if ((((uint64_t)*(const uint64_t *)(uintptr_t)oopsOop >> rememberedBitShift()) & 1ULL) == 0ULL) {
            if ((usqInt)oopsOop >= 0x20000000000ULL) {
                remember(getFromPermToNewSpaceRememberedSet(), (sqInt)oopsOop);
            } else {
                remember(GIV(fromOldSpaceRememberedSet), (sqInt)oopsOop);
            }
        }
    }
}

static int
llvmir_delimcc_validate_raw_template(Oop oopsOop, Oop metaOop, uint32_t *out_nframes)
{
    if (oopsOop == 0 || !OOP_IS_PTR(oopsOop) || !isArray((sqInt)oopsOop)) return 0;
    if (metaOop == 0 || !OOP_IS_PTR(metaOop) || !isBytes((sqInt)metaOop)) return 0;
    size_t metaLen = (size_t)byteSizeOf((sqInt)metaOop);
    if (metaLen == 0U || (metaLen & 15U) != 0U) return 0;
    uint32_t nframes = (uint32_t)(metaLen >> 4);
    if (nframes == 0U || nframes > LLVMIR_DELIMCC_MAX_RAW_FRAMES) return 0;

    uint32_t totalSlots = (uint32_t)numSlotsOf((sqInt)oopsOop);
    const Oop *oopsSrc = (const Oop *)((const char *)(uintptr_t)oopsOop + SPUR_BASE_HEADER_SIZE);
    const uint32_t *metaSrc = (const uint32_t *)((const char *)(uintptr_t)metaOop + SPUR_BASE_HEADER_SIZE);
    uint32_t idx = 0U;
    for (uint32_t k = 0U; k < nframes; k++) {
        uint32_t flags32  = metaSrc[k * 4U + 0U];
        uint32_t numArgs  = metaSrc[k * 4U + 1U];
        uint32_t numBelow = metaSrc[k * 4U + 2U];
        uint32_t ipOffset = metaSrc[k * 4U + 3U];
        if ((flags32 & 1U) != 1U || (flags32 & 0x00FF0000U) != 0U) return 0;
        if (((flags32 >> 8) & 0xFFU) != numArgs || numArgs > 15U || numBelow > 64U) return 0;
        if (ipOffset < 15U || ipOffset >= 65536U) return 0;
        uint32_t need = 3U + numArgs + numBelow;
        if (idx + need > totalSlots) return 0;
        Oop mOop = llvmir_delimcc_follow_fwd(oopsSrc[idx]);
        if (mOop == 0 || !OOP_IS_PTR(mOop)) return 0;
        uint32_t mfmt = ((*(const uint32_t *)(uintptr_t)mOop) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (mfmt < 24U || mfmt > 31U) return 0;
        g_delimcc_raw_oop_offs[k] = idx;
        idx += need;
    }
    if (idx != totalSlots) return 0;
    *out_nframes = nframes;
    return 1;
}

static void
llvmir_delimcc_unpack_raw_slice_onto(Oop oopsOop, Oop metaOop, uint32_t nframes,
                                     Oop baseCallerCtx, Oop retVal)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    const Oop *oopsSrc = (const Oop *)((const char *)(uintptr_t)oopsOop + SPUR_BASE_HEADER_SIZE);
    const uint32_t *metaSrc = (const uint32_t *)((const char *)(uintptr_t)metaOop + SPUR_BASE_HEADER_SIZE);

    StackPage *curUnpackPage = newStackPage();
    markStackPageMostRecentlyUsed(curUnpackPage);
    *(Oop *)(curUnpackPage->baseAddress)     = baseCallerCtx;
    *(Oop *)(curUnpackPage->baseAddress - 8) = (Oop)GIV(nilObj);
    char *curSP = curUnpackPage->baseAddress - 8;
    char *curFP = NULL;
    char *prevResumeIP = NULL;
    Oop topMethodOop = 0;

    for (int32_t k = (int32_t)nframes - 1; k >= 0; k--) {
        uint32_t uk       = (uint32_t)k;
        uint32_t flags32  = metaSrc[uk * 4U + 0U];
        uint32_t numArgs  = metaSrc[uk * 4U + 1U];
        uint32_t numBelow = metaSrc[uk * 4U + 2U];
        uint32_t ipOffset = metaSrc[uk * 4U + 3U];
        uint32_t oopIdx   = g_delimcc_raw_oop_offs[uk];

        ptrdiff_t frameBytes = (ptrdiff_t)(8U + numArgs + numBelow) * 8;
        if (curFP != NULL && (curSP - frameBytes) < (curUnpackPage->realStackLimit + 64)) {
            curSP -= 8;
            *(char **)curSP = prevResumeIP;
            curUnpackPage->headFP = curFP;
            curUnpackPage->headSP = curSP;
            Oop joinCtx = (Oop)marryFrameSP(curFP, curSP + 8);
            StackPage *nextPage = newStackPage();
            markStackPageMostRecentlyUsed(nextPage);
            *(Oop *)(nextPage->baseAddress)     = joinCtx;
            *(Oop *)(nextPage->baseAddress - 8) = (Oop)GIV(nilObj);
            curUnpackPage = nextPage;
            curSP = nextPage->baseAddress - 8;
            curFP = NULL;
        }

        Oop methodOop   = llvmir_delimcc_follow_fwd(oopsSrc[oopIdx + 0U]);
        Oop receiverOop = llvmir_delimcc_follow_fwd(oopsSrc[oopIdx + 1U]);
        Oop stackedOop  = llvmir_delimcc_follow_fwd(oopsSrc[oopIdx + 2U]);

        curSP -= 8;
        *(Oop *)curSP = stackedOop;
        for (uint32_t j = 0U; j < numArgs; j++) {
            curSP -= 8;
            *(Oop *)curSP = llvmir_delimcc_follow_fwd(oopsSrc[oopIdx + 3U + j]);
        }
        curSP -= 8;
        if (curFP == NULL) {
            *(Oop *)curSP = (Oop)GIV(nilObj);
        } else {
            *(char **)curSP = prevResumeIP;
        }
        curSP -= 8;
        *(char **)curSP = curFP;
        char *newFP = curSP;
        if (curFP == NULL) {
            curUnpackPage->baseFP = newFP;
        }
        curSP -= 8;
        *(Oop *)curSP = methodOop;
        curSP -= 8;
        *(Oop *)curSP = (Oop)GIV(nilObj);
        curSP -= 8;
        *(uint64_t *)curSP = (uint64_t)flags32;
        curSP -= 8;
        *(Oop *)curSP = receiverOop;
        for (uint32_t j = 0U; j < numBelow; j++) {
            curSP -= 8;
            *(Oop *)curSP = llvmir_delimcc_follow_fwd(oopsSrc[oopIdx + 3U + numArgs + j]);
        }

        curFP = newFP;
        prevResumeIP = (char *)(uintptr_t)methodOop + ipOffset;
        if (k == 0) {
            topMethodOop = methodOop;
        }
    }

    curSP -= 8;
    *(Oop *)curSP = retVal;
    curUnpackPage->headFP = curFP;
    curUnpackPage->headSP = curSP;

    GIV(stackPage) = curUnpackPage;
    if (GIV(stackLimit) != (char *)(usqInt)-1) {
        GIV(stackLimit) = curUnpackPage->stackLimit;
    }
    markStackPageMostRecentlyUsed(curUnpackPage);
    GIV(framePointer)       = curFP;
    GIV(stackPointer)       = curSP;
    GIV(instructionPointer) = prevResumeIP;
    GIV(method)             = (usqInt)topMethodOop;
}

static inline Oop
llvmir_delimcc_ensure_married(char *fp)
{
    if (byteAt((sqInt)(fp + FoxIFrameFlags) + 2) != 0) {
        return *(Oop *)(fp + FoxThisContext);
    }
    return (Oop)marryFrameSP(fp, fp + FoxIFReceiver);
}

static inline int
llvmir_delimcc_page_has_married_frame(StackPage *pg)
{
    for (char *f = pg->headFP; f != NULL; f = *(char **)(f + FoxSavedFP)) {
        if (byteAt((sqInt)(f + FoxIFrameFlags) + 2) != 0) {
            return 1;
        }
    }
    return 0;
}

static inline void
llvmir_delimcc_retire_abandoned_page(StackPage *pg)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (pg->baseFP == NULL) return;
    if (llvmir_delimcc_page_has_married_frame(pg)) {
        *(Oop *)(pg->baseAddress) = (Oop)GIV(nilObj);
        divorceFramesIn(pg);
    } else {
        freeStackPage(pg);
    }
}

/* Walk a detached married StackPage slice chain from topCtx down to terminal nilObj.
 * Returns number of live StackPages (>= 1) on success, or 0 if any page was divorced,
 * active, cyclic, or does not terminate at nilObj. */
static int
llvmir_delimcc_collect_slice_pages(Oop topCtx, StackPage *curPage,
                                   StackPage **out_pages, int max_pages)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!llvmir_delimcc_is_married_ctx(topCtx)) return 0;
    char *topFP = (char *)(uintptr_t)((*(const Oop *)((const char *)(uintptr_t)topCtx + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
    StackPage *pg = stackPageFor(topFP);
    if (!pg || pg == curPage || pg->baseFP == NULL || pg->headFP != topFP) {
        return 0;
    }
    int n = 0;
    out_pages[n++] = pg;
    while (1) {
        Oop baseCaller = *(Oop *)(pg->baseAddress);
        if (baseCaller == (Oop)GIV(nilObj)) {
            return n;
        }
        if (n >= max_pages || !llvmir_delimcc_is_married_ctx(baseCaller)) {
            return 0;
        }
        char *nextFP = (char *)(uintptr_t)((*(const Oop *)((const char *)(uintptr_t)baseCaller + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
        StackPage *nextPg = stackPageFor(nextFP);
        if (!nextPg || nextPg == curPage || nextPg->baseFP == NULL || nextPg->headFP != nextFP) {
            return 0;
        }
        for (int i = 0; i < n; i++) {
            if (out_pages[i] == nextPg) return 0;
        }
        out_pages[n++] = nextPg;
        pg = nextPg;
    }
}

static void
llvmir_delimcc_prim_capture_slice(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 5) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage || curPage != mostRecentlyUsedPage()
        || !llvmir_delimcc_is_direct_prim_call()
        || !llvmir_delimcc_eden_has_headroom(16U * 512U)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    /* Write back active headFP/headSP BEFORE calling isWidowedContext()! */
    char *cutFP = GIV(framePointer);
    char *sp    = GIV(stackPointer);
    curPage->headFP = cutFP;
    curPage->headSP = sp;

    Oop outPairOop     = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop incDelimOop    = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    Oop delimitMethOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));
    Oop promptOop      = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 24));
    Oop aContextOop    = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 32));
    int includeDelim;
    if (incDelimOop == (Oop)GIV(trueObj)) {
        includeDelim = 1;
    } else if (incDelimOop == (Oop)GIV(falseObj)) {
        includeDelim = 0;
    } else {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (!OOP_IS_PTR(outPairOop) || !isArray((sqInt)outPairOop)
        || numSlotsOf((sqInt)outPairOop) != 2 || isObjImmutable((sqInt)outPairOop)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (!llvmir_delimcc_is_married_ctx(aContextOop) || !OOP_IS_PTR(delimitMethOop)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }

    char *aFP = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)aContextOop + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
    if (stackPageFor(aFP) != curPage || *(char **)(cutFP + FoxSavedFP) != aFP) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    /* Walk raw frames across StackPages from aFP's caller down to delimiter */
    StackPage *visitedPages[LLVMIR_DELIMCC_MAX_PAGES];
    int numVisited = 0;
    visitedPages[numVisited++] = curPage;

    StackPage *walkPage  = curPage;
    char *cur            = *(char **)(aFP + FoxSavedFP);
    char *prev           = NULL;
    StackPage *prevPage  = NULL;
    char *delimFP        = NULL;
    StackPage *delimPage = NULL;
    char *aboveFP        = NULL;
    StackPage *abovePage = NULL;
    int depth            = 0;

    while (1) {
        if (cur == NULL) {
            Oop baseCaller = *(Oop *)(walkPage->baseAddress);
            if (baseCaller == (Oop)GIV(nilObj)) {
                GIV(primFailCode) = PrimErrNotFound;
                return;
            }
            if (!llvmir_delimcc_is_married_ctx(baseCaller) || numVisited >= LLVMIR_DELIMCC_MAX_PAGES) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            char *nextFP = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)baseCaller + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
            StackPage *nextPage = stackPageFor(nextFP);
            if (!nextPage || nextPage->baseFP == NULL || nextPage->headFP != nextFP) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            for (int i = 0; i < numVisited; i++) {
                if (visitedPages[i] == nextPage) {
                    GIV(primFailCode) = PrimErrGenericFailure;
                    return;
                }
            }
            visitedPages[numVisited++] = nextPage;
            walkPage = nextPage;
            cur = nextFP;
        }
        if (llvmir_delimcc_is_delimiter_frame(*(Oop *)(cur + FoxIFReceiver),
                                              *(Oop *)(cur + FoxMethod),
                                              promptOop, delimitMethOop)) {
            delimFP   = cur;
            delimPage = walkPage;
            aboveFP   = prev;
            abovePage = prevPage;
            break;
        }
        if (llvmir_delimcc_method_is_unwind_or_handler(*(Oop *)(cur + FoxMethod))) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
        prev = cur;
        prevPage = walkPage;
        cur = *(char **)(cur + FoxSavedFP);
        depth++;
        if (depth > LLVMIR_DELIMCC_MAX_SLICE_FRMS) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
    }

    if (!includeDelim && aboveFP == NULL) {
        /* Empty continuation; let Smalltalk path return PartialContinuation with empty template */
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    if (numVisited + 4 > (int)GIV(numStackPages)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    char *delimCallerFP = *(char **)(delimFP + FoxSavedFP);
    Oop delimCallerCtx = 0;
    if (delimCallerFP == NULL) {
        Oop baseCtx = *(Oop *)(delimPage->baseAddress);
        if (baseCtx == (Oop)GIV(nilObj) || !llvmir_delimcc_is_ctx_oop(baseCtx)) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
        delimCallerCtx = baseCtx;
    }

    /* Protect ALL visited pages of the slice from LRU eviction during newStackPage()! */
    for (int i = numVisited - 1; i >= 0; i--) {
        markStackPageMostRecentlyUsed(visitedPages[i]);
    }

    if (delimPage == curPage) {
        /* === Single-Page Path (including delimFP == curPage->baseFP boundary!) === */
        StackPage *slicePage = NULL;
        if (delimCallerFP != NULL) {
            delimCallerCtx = llvmir_delimcc_ensure_married(delimCallerFP);
            slicePage = newStackPage();
            moveFramesInthroughtoPage(curPage, delimFP, slicePage);
            markStackPageMostRecentlyUsed(slicePage);
            if (!includeDelim) {
                char *f = slicePage->headFP;
                char *aboveOnSlice = NULL;
                while (f != NULL && f != slicePage->baseFP) {
                    char *nextF = *(char **)(f + FoxSavedFP);
                    if (nextF == slicePage->baseFP) {
                        aboveOnSlice = f;
                        break;
                    }
                    f = nextF;
                }
                StackPage *slicePage2 = newStackPage();
                moveFramesInthroughtoPage(slicePage, aboveOnSlice, slicePage2);
                llvmir_delimcc_retire_abandoned_page(slicePage);
                slicePage = slicePage2;
                markStackPageMostRecentlyUsed(slicePage);
            }
        } else {
            /* delimFP == curPage->baseFP */
            if (includeDelim) {
                slicePage = curPage;
            } else {
                llvmir_delimcc_ensure_married(curPage->baseFP);
                slicePage = newStackPage();
                moveFramesInthroughtoPage(curPage, aboveFP, slicePage);
                markStackPageMostRecentlyUsed(slicePage);
                llvmir_delimcc_retire_abandoned_page(curPage);
            }
        }

        char *aFPNow = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)aContextOop + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
        char *sliceTopFP = *(char **)(aFPNow + FoxSavedFP);
        Oop sliceTopCtx = llvmir_delimcc_ensure_married(sliceTopFP);
        Oop sliceBottomCtx = llvmir_delimcc_ensure_married(slicePage->baseFP);

        StackPage *activePage = newStackPage();
        moveFramesInthroughtoPage(slicePage, aFPNow, activePage);
        *(Oop *)(activePage->baseAddress) = delimCallerCtx;
        *(Oop *)(slicePage->baseAddress)  = (Oop)GIV(nilObj);

        storePointerofObjectwithValue(0, (sqInt)outPairOop, (sqInt)sliceTopCtx);
        storePointerofObjectwithValue(1, (sqInt)outPairOop, (sqInt)sliceBottomCtx);

        GIV(stackPage) = activePage;
        if (GIV(stackLimit) != (char *)(usqInt)-1) {
            GIV(stackLimit) = activePage->stackLimit;
        }
        markStackPageMostRecentlyUsed(activePage);
        GIV(framePointer) = activePage->headFP;
        char *nsp = activePage->headSP + (5 * 8);
        *(Oop *)nsp = outPairOop;
        GIV(stackPointer) = nsp;
        return;
    }

    /* === Multi-Page O(1) Page-Chain Relinking Path (delimPage != curPage) === */
    if (delimCallerFP != NULL) {
        delimCallerCtx = llvmir_delimcc_ensure_married(delimCallerFP);
    }

    Oop sliceBottomCtx = 0;
    if (includeDelim) {
        StackPage *bottomSlicePage = NULL;
        if (delimCallerFP == NULL) {
            bottomSlicePage = delimPage;
        } else {
            bottomSlicePage = newStackPage();
            moveFramesInthroughtoPage(delimPage, delimFP, bottomSlicePage);
            markStackPageMostRecentlyUsed(bottomSlicePage);
        }
        *(Oop *)(bottomSlicePage->baseAddress) = (Oop)GIV(nilObj);
        sliceBottomCtx = llvmir_delimcc_ensure_married(bottomSlicePage->baseFP);
    } else {
        /* control0: / withSubCont: (exclude delimFP) */
        if (abovePage != delimPage) {
            /* delimFP == delimPage->headFP and aboveFP == abovePage->baseFP */
            *(Oop *)(abovePage->baseAddress) = (Oop)GIV(nilObj);
            sliceBottomCtx = llvmir_delimcc_ensure_married(abovePage->baseFP);
            if (delimCallerFP == NULL) {
                llvmir_delimcc_retire_abandoned_page(delimPage);
            } else {
                StackPage *tmpPage = newStackPage();
                moveFramesInthroughtoPage(delimPage, delimFP, tmpPage);
                llvmir_delimcc_retire_abandoned_page(tmpPage);
            }
        } else {
            /* aboveFP is strictly above delimFP on delimPage */
            llvmir_delimcc_ensure_married(delimFP);
            StackPage *bottomSlicePage = newStackPage();
            moveFramesInthroughtoPage(delimPage, aboveFP, bottomSlicePage);
            markStackPageMostRecentlyUsed(bottomSlicePage);
            if (delimCallerFP == NULL) {
                llvmir_delimcc_retire_abandoned_page(delimPage);
            } else {
                StackPage *tmpPage = newStackPage();
                moveFramesInthroughtoPage(delimPage, delimFP, tmpPage);
                llvmir_delimcc_retire_abandoned_page(tmpPage);
            }
            *(Oop *)(bottomSlicePage->baseAddress) = (Oop)GIV(nilObj);
            sliceBottomCtx = llvmir_delimcc_ensure_married(bottomSlicePage->baseFP);
        }
    }

    char *aFPNow = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)aContextOop + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
    char *sliceTopFP = *(char **)(aFPNow + FoxSavedFP);
    Oop sliceTopCtx = 0;
    StackPage *activePage = NULL;
    if (sliceTopFP == NULL) {
        /* [aFPNow .. cutFP] occupies ALL of curPage! */
        sliceTopCtx = *(Oop *)(curPage->baseAddress);
        activePage = curPage;
        *(Oop *)(activePage->baseAddress) = delimCallerCtx;
    } else {
        sliceTopCtx = llvmir_delimcc_ensure_married(sliceTopFP);
        activePage = newStackPage();
        moveFramesInthroughtoPage(curPage, aFPNow, activePage);
        *(Oop *)(activePage->baseAddress) = delimCallerCtx;
    }

    storePointerofObjectwithValue(0, (sqInt)outPairOop, (sqInt)sliceTopCtx);
    storePointerofObjectwithValue(1, (sqInt)outPairOop, (sqInt)sliceBottomCtx);

    GIV(stackPage) = activePage;
    if (GIV(stackLimit) != (char *)(usqInt)-1) {
        GIV(stackLimit) = activePage->stackLimit;
    }
    markStackPageMostRecentlyUsed(activePage);
    GIV(framePointer) = activePage->headFP;
    char *nsp = activePage->headSP + (5 * 8);
    *(Oop *)nsp = outPairOop;
    GIV(stackPointer) = nsp;
}

static void
llvmir_delimcc_prim_resume_one_shot(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 2) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage
        || !llvmir_delimcc_is_direct_prim_call()
        || !llvmir_delimcc_eden_has_headroom(4U * 512U)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    curPage->headFP = GIV(framePointer);
    curPage->headSP = GIV(stackPointer);
    char *sp = GIV(stackPointer);
    Oop retVal = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop topCtx = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    if (!llvmir_delimcc_is_married_ctx(topCtx)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }

    StackPage *slicePages[LLVMIR_DELIMCC_MAX_PAGES];
    int numSlicePages = llvmir_delimcc_collect_slice_pages(topCtx, curPage, slicePages, LLVMIR_DELIMCC_MAX_PAGES);
    if (numSlicePages <= 0 || numSlicePages + 2 > (int)GIV(numStackPages)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    StackPage *topSlicePage    = slicePages[0];
    StackPage *bottomSlicePage = slicePages[numSlicePages - 1];

    Oop rcvrOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));
    if (rcvrOop != 0 && OOP_IS_PTR(rcvrOop)
        && (((*(const uint32_t *)(uintptr_t)rcvrOop) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) == 1U
        && numSlotsOf((sqInt)rcvrOop) >= 6) {
        Oop rBot = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(4, (sqInt)rcvrOop));
        if (rBot != (Oop)GIV(nilObj)) {
            if (byteAt((sqInt)(bottomSlicePage->baseFP + FoxIFrameFlags) + 2) == 0
                || llvmir_delimcc_follow_fwd(*(Oop *)(bottomSlicePage->baseFP + FoxThisContext)) != rBot) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
        }
    }

    char *voFP = GIV(framePointer);
    if (byteAt((sqInt)(voFP + FoxIFrameFlags) + 2) != 0
        || byteAt((sqInt)(voFP + FoxIFrameFlags) + 3) != 0) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    for (int i = numSlicePages - 1; i >= 0; i--) {
        markStackPageMostRecentlyUsed(slicePages[i]);
    }

    char *voCallerFP = *(char **)(voFP + FoxSavedFP);
    Oop voCallerCtx;
    if (voCallerFP == NULL) {
        voCallerCtx = *(Oop *)(curPage->baseAddress);
        freeStackPage(curPage);
    } else {
        uint32_t voNumArgs = (uint32_t)byteAt((sqInt)(voFP + FoxIFrameFlags) + 1);
        int64_t voRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)voNumArgs * 8);
        char *voRetIP = *(char **)(voFP + FoxCallerSavedIP);
        curPage->headFP = voCallerFP;
        curPage->headSP = voFP + voRcvrOff;
        *(char **)(curPage->headSP) = voRetIP;
        voCallerCtx = (byteAt((sqInt)(voCallerFP + FoxIFrameFlags) + 2) != 0)
            ? *(Oop *)(voCallerFP + FoxThisContext)
            : (Oop)marryFrameSP(voCallerFP, curPage->headSP + 8);
        markStackPageMostRecentlyUsed(curPage);
    }

    *(Oop *)(bottomSlicePage->baseAddress) = voCallerCtx;

    GIV(stackPage) = topSlicePage;
    if (GIV(stackLimit) != (char *)(usqInt)-1) {
        GIV(stackLimit) = topSlicePage->stackLimit;
    }
    markStackPageMostRecentlyUsed(topSlicePage);

    char *savedIP = *(char **)(topSlicePage->headSP);
    *(Oop *)(topSlicePage->headSP) = retVal;
    GIV(framePointer)       = topSlicePage->headFP;
    GIV(stackPointer)       = topSlicePage->headSP;
    GIV(instructionPointer) = savedIP;
    GIV(method)             = (usqInt)(*(Oop *)(topSlicePage->headFP + FoxMethod));
}

static void
llvmir_delimcc_prim_divorce_slice(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 1) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    if (GIV(stackPage)) {
        GIV(stackPage)->headFP = GIV(framePointer);
        GIV(stackPage)->headSP = GIV(stackPointer);
    }
    char *sp = GIV(stackPointer);
    Oop curCtx = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    int didDivorce = 0;
    int guard = 0;
    while (curCtx != 0 && OOP_IS_PTR(curCtx) && curCtx != (Oop)GIV(nilObj) && guard++ < 8192) {
        curCtx = llvmir_delimcc_follow_fwd(curCtx);
        if (!llvmir_delimcc_is_ctx_oop(curCtx)) {
            break;
        }
        if (llvmir_delimcc_is_married_ctx(curCtx)) {
            if (!llvmir_delimcc_eden_has_headroom(96U * 512U)) {
                break;
            }
            char *fp = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)curCtx + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
            StackPage *pg = stackPageFor(fp);
            if (!pg || pg == GIV(stackPage) || pg->baseFP == NULL) {
                break;
            }
            Oop nextBase = *(Oop *)(pg->baseAddress);
            divorceFramesIn(pg);
            didDivorce = 1;
            curCtx = nextBase;
        } else {
            curCtx = *(Oop *)((char *)(uintptr_t)curCtx + SPUR_BASE_HEADER_SIZE);
        }
    }
    char *nsp = sp + 8;
    *(Oop *)nsp = didDivorce ? (Oop)GIV(trueObj) : (Oop)GIV(falseObj);
    GIV(stackPointer) = nsp;
}

static void
llvmir_delimcc_prim_is_slice_married(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 1) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    if (GIV(stackPage)) {
        GIV(stackPage)->headFP = GIV(framePointer);
        GIV(stackPage)->headSP = GIV(stackPointer);
    }
    char *sp = GIV(stackPointer);
    Oop topCtx = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    int married = 0;
    if (llvmir_delimcc_is_married_ctx(topCtx)) {
        char *sliceFP = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)topCtx + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
        StackPage *slicePage = stackPageFor(sliceFP);
        if (slicePage && slicePage != GIV(stackPage) && slicePage->baseFP != NULL) {
            married = 1;
        }
    }
    char *nsp = sp + 8;
    *(Oop *)nsp = married ? (Oop)GIV(trueObj) : (Oop)GIV(falseObj);
    GIV(stackPointer) = nsp;
}

static void
llvmir_delimcc_prim_snapshot_and_resume_slice(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage
        || !llvmir_delimcc_is_direct_prim_call()
        || !llvmir_delimcc_eden_has_headroom(8U * 512U)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    char *voFP = GIV(framePointer);
    char *sp   = GIV(stackPointer);
    curPage->headFP = voFP;
    curPage->headSP = sp;

    if (byteAt((sqInt)(voFP + FoxIFrameFlags) + 2) != 0
        || byteAt((sqInt)(voFP + FoxIFrameFlags) + 3) != 0) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    Oop retVal           = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop templateClassOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    Oop topCtx           = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));
    Oop rcvrOop          = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 24));

    if (rcvrOop == 0 || !OOP_IS_PTR(rcvrOop) || isObjImmutable((sqInt)rcvrOop)) {
        GIV(primFailCode) = PrimErrBadReceiver;
        return;
    }
    uint32_t rh = *(const uint32_t *)(uintptr_t)rcvrOop;
    uint32_t rfmt = (rh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (rfmt != 1U || numSlotsOf((sqInt)rcvrOop) < 6) {
        GIV(primFailCode) = PrimErrBadReceiver;
        return;
    }
    if (templateClassOop == 0 || !OOP_IS_PTR(templateClassOop) || !objCouldBeClassObj((sqInt)templateClassOop)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    Oop clsSpecOop = *(const Oop *)((const char *)(uintptr_t)templateClassOop + 8U + (size_t)InstanceSpecificationIndex * 8U);
    if (!OOP_IS_SMI(clsSpecOop)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    uint64_t clsFmt = (uint64_t)SMI_VAL(clsSpecOop);
    uint32_t instFmt = (uint32_t)((clsFmt >> 16) & SPUR_FORMAT_MASK);
    uint32_t nfixed  = (uint32_t)(clsFmt & 0xFFFFULL);
    if (instFmt != 1U || nfixed < 2U) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }

    Oop rFrom = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(0, (sqInt)rcvrOop));
    Oop rTpl  = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(2, (sqInt)rcvrOop));
    Oop rOrig = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(3, (sqInt)rcvrOop));
    Oop rBot  = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(4, (sqInt)rcvrOop));
    Oop rSpnt = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(5, (sqInt)rcvrOop));
    if (rFrom != topCtx || rTpl != (Oop)GIV(nilObj) || rOrig != (Oop)GIV(nilObj) || rSpnt != (Oop)GIV(nilObj)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    StackPage *slicePages[LLVMIR_DELIMCC_MAX_PAGES];
    int numSlicePages = llvmir_delimcc_collect_slice_pages(topCtx, curPage, slicePages, LLVMIR_DELIMCC_MAX_PAGES);
    if (numSlicePages <= 0 || numSlicePages + 3 > (int)GIV(numStackPages)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    if (rBot != (Oop)GIV(nilObj)) {
        StackPage *botChkPage = slicePages[numSlicePages - 1];
        if (byteAt((sqInt)(botChkPage->baseFP + FoxIFrameFlags) + 2) == 0
            || llvmir_delimcc_follow_fwd(*(Oop *)(botChkPage->baseFP + FoxThisContext)) != rBot) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
    }

    LLVMIRDelimccSliceBounds bounds;
    memset(&bounds, 0, sizeof(bounds));
    bounds.numPages    = numSlicePages;
    bounds.selfContOop = rcvrOop;
    for (int p = 0; p < numSlicePages; p++) {
        bounds.pages[p]  = slicePages[p];
        bounds.lowFP[p]  = slicePages[p]->headFP;
        bounds.highFP[p] = slicePages[p]->baseFP;
    }

    uint32_t nframes = 0U;
    uint32_t totalOops = 0U;
    for (int p = 0; p < numSlicePages; p++) {
        StackPage *pg = slicePages[p];
        char *fp       = pg->headFP;
        char *resumeIP = *(char **)(pg->headSP);
        char *hotSP    = pg->headSP + 8;
        while (fp != NULL) {
            if (nframes >= LLVMIR_DELIMCC_MAX_RAW_FRAMES) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            char *nextFP = *(char **)(fp + FoxSavedFP);
            int isBoundary = (fp == pg->headFP) || (nextFP == NULL);
            if (!llvmir_delimcc_check_and_describe_raw_frame(fp, hotSP, resumeIP,
                                                             isBoundary, 0, &bounds,
                                                             &g_delimcc_raw_desc[nframes])) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            totalOops += 3U + g_delimcc_raw_desc[nframes].numArgs + g_delimcc_raw_desc[nframes].numBelow;
            nframes++;
            if (nextFP == NULL) break;
            uint32_t prevNumArgs = (uint32_t)byteAt((sqInt)(fp + FoxIFrameFlags) + 1);
            int64_t prevRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)prevNumArgs * 8);
            resumeIP = *(char **)(fp + FoxCallerSavedIP);
            hotSP    = fp + prevRcvrOff + 8;
            fp       = nextFP;
        }
    }
    if (nframes == 0U) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    for (int i = numSlicePages - 1; i >= 0; i--) {
        markStackPageMostRecentlyUsed(slicePages[i]);
    }
    markStackPageMostRecentlyUsed(curPage);

    /* Allocate rawTplOop, pairOop, oopsOop, metaOop ONLY AFTER 100% plainness scan succeeded!
     * Root intermediate allocations via PartialContinuation's template slot (ivar 2) and reload
     * every Oop across instantiateClassindexableSize calls for strict Spur64 GC safety. */
    Oop rawTplOop = (Oop)instantiateClassindexableSize((sqInt)templateClassOop, 0);
    if (!rawTplOop) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    rcvrOop = llvmir_delimcc_follow_fwd(*(Oop *)(GIV(stackPointer) + 24));
    storePointerofObjectwithValue(2, (sqInt)rcvrOop, (sqInt)rawTplOop);

    Oop pairOop = (Oop)instantiateClassindexableSize(splObj(ClassArray), 2);
    if (!pairOop) {
        rcvrOop = llvmir_delimcc_follow_fwd(*(Oop *)(GIV(stackPointer) + 24));
        storePointerofObjectwithValue(2, (sqInt)rcvrOop, GIV(nilObj));
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    rcvrOop   = llvmir_delimcc_follow_fwd(*(Oop *)(GIV(stackPointer) + 24));
    rawTplOop = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(2, (sqInt)rcvrOop));
    storePointerofObjectwithValue(0, (sqInt)rawTplOop, (sqInt)pairOop);

    Oop oopsOop = (Oop)instantiateClassindexableSize(splObj(ClassArray), (sqInt)totalOops);
    if (!oopsOop) {
        rcvrOop = llvmir_delimcc_follow_fwd(*(Oop *)(GIV(stackPointer) + 24));
        storePointerofObjectwithValue(2, (sqInt)rcvrOop, GIV(nilObj));
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    rcvrOop   = llvmir_delimcc_follow_fwd(*(Oop *)(GIV(stackPointer) + 24));
    rawTplOop = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(2, (sqInt)rcvrOop));
    pairOop   = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(0, (sqInt)rawTplOop));
    storePointerofObjectwithValue(0, (sqInt)pairOop, (sqInt)oopsOop);

    Oop metaOop = (Oop)instantiateClassindexableSize(splObj(ClassByteArray), (sqInt)(nframes * 16U));
    if (!metaOop) {
        rcvrOop = llvmir_delimcc_follow_fwd(*(Oop *)(GIV(stackPointer) + 24));
        storePointerofObjectwithValue(2, (sqInt)rcvrOop, GIV(nilObj));
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    sp        = GIV(stackPointer);
    retVal    = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    rcvrOop   = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 24));
    rawTplOop = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(2, (sqInt)rcvrOop));
    pairOop   = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(0, (sqInt)rawTplOop));
    oopsOop   = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(0, (sqInt)pairOop));
    storePointerofObjectwithValue(1, (sqInt)pairOop, (sqInt)metaOop);

    llvmir_delimcc_pack_raw_frames(nframes, oopsOop, metaOop);

    storePointerofObjectwithValue(0, (sqInt)rcvrOop, GIV(nilObj));
    storePointerofObjectwithValue(4, (sqInt)rcvrOop, GIV(nilObj));

    /* Now resume slicePages[0] directly for Shot 1 (zero extra unpack on Shot 1!) */
    StackPage *topSlicePage    = slicePages[0];
    StackPage *bottomSlicePage = slicePages[numSlicePages - 1];

    char *voCallerFP = *(char **)(voFP + FoxSavedFP);
    Oop voCallerCtx;
    if (voCallerFP == NULL) {
        voCallerCtx = *(Oop *)(curPage->baseAddress);
        freeStackPage(curPage);
    } else {
        uint32_t voNumArgs = (uint32_t)byteAt((sqInt)(voFP + FoxIFrameFlags) + 1);
        int64_t voRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)voNumArgs * 8);
        char *voRetIP = *(char **)(voFP + FoxCallerSavedIP);
        curPage->headFP = voCallerFP;
        curPage->headSP = voFP + voRcvrOff;
        *(char **)(curPage->headSP) = voRetIP;
        voCallerCtx = (byteAt((sqInt)(voCallerFP + FoxIFrameFlags) + 2) != 0)
            ? *(Oop *)(voCallerFP + FoxThisContext)
            : (Oop)marryFrameSP(voCallerFP, curPage->headSP + 8);
        markStackPageMostRecentlyUsed(curPage);
    }

    *(Oop *)(bottomSlicePage->baseAddress) = voCallerCtx;

    GIV(stackPage) = topSlicePage;
    if (GIV(stackLimit) != (char *)(usqInt)-1) {
        GIV(stackLimit) = topSlicePage->stackLimit;
    }
    markStackPageMostRecentlyUsed(topSlicePage);

    char *savedIP = *(char **)(topSlicePage->headSP);
    *(Oop *)(topSlicePage->headSP) = retVal;
    GIV(framePointer)       = topSlicePage->headFP;
    GIV(stackPointer)       = topSlicePage->headSP;
    GIV(instructionPointer) = savedIP;
    GIV(method)             = (usqInt)(*(Oop *)(topSlicePage->headFP + FoxMethod));
}

static void
llvmir_delimcc_prim_resume_raw_slice(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage
        || !llvmir_delimcc_is_direct_prim_call()
        || !llvmir_delimcc_eden_has_headroom(64U * 512U)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    char *voFP = GIV(framePointer);
    char *sp   = GIV(stackPointer);
    curPage->headFP = voFP;
    curPage->headSP = sp;

    if (byteAt((sqInt)(voFP + FoxIFrameFlags) + 2) != 0
        || byteAt((sqInt)(voFP + FoxIFrameFlags) + 3) != 0) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    Oop retVal  = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop metaOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    Oop oopsOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));
    uint32_t nframes = 0U;
    if (!llvmir_delimcc_validate_raw_template(oopsOop, metaOop, &nframes)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if ((int)(nframes / 36U) + 4 > (int)GIV(numStackPages)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    char *voCallerFP = *(char **)(voFP + FoxSavedFP);
    Oop voCallerCtx;
    if (voCallerFP == NULL) {
        voCallerCtx = *(Oop *)(curPage->baseAddress);
        freeStackPage(curPage);
    } else {
        uint32_t voNumArgs = (uint32_t)byteAt((sqInt)(voFP + FoxIFrameFlags) + 1);
        int64_t voRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)voNumArgs * 8);
        char *voRetIP = *(char **)(voFP + FoxCallerSavedIP);
        curPage->headFP = voCallerFP;
        curPage->headSP = voFP + voRcvrOff;
        *(char **)(curPage->headSP) = voRetIP;
        voCallerCtx = (byteAt((sqInt)(voCallerFP + FoxIFrameFlags) + 2) != 0)
            ? *(Oop *)(voCallerFP + FoxThisContext)
            : (Oop)marryFrameSP(voCallerFP, curPage->headSP + 8);
        markStackPageMostRecentlyUsed(curPage);
    }

    llvmir_delimcc_unpack_raw_slice_onto(oopsOop, metaOop, nframes, voCallerCtx, retVal);
}

/* Sound SistaV1 bytecode analyzer for 1-arg call/cc block `cb`:
 *   Bit 2 (4)  = kUnused      (temp 0 never read/written and no pushThisContext)
 *   Bit 3 (8)  = kEscapeOnly  (temp 0 used strictly as receiver of #value:/#value/#cull:)
 *   Bit 5 (32) = hasClosure   (cb contains pushFullClosure 249)
 *   Bit 6 (64) = hasArrayCap  (cb packs temp 0 into brace array 231) */
static uint32_t
llvmir_delimcc_classify_callcc_block(Oop blockOop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    blockOop = llvmir_delimcc_follow_fwd(blockOop);
    if (blockOop == 0 || !OOP_IS_PTR(blockOop)) return 0U;
    uint32_t bh = *(const uint32_t *)(uintptr_t)blockOop;
    uint32_t bci = bh & SPUR_CLASS_INDEX_MASK;
    int ckind = (bci == ClassFullBlockClosureCompactIndex) ? 0 : llvmir_delimcc_closure_kind(bci);
    if (bci != ClassFullBlockClosureCompactIndex && ckind == 0) {
        return 0U;
    }
    if (numSlotsOf((sqInt)blockOop) < 4) return 0U;
    Oop naOop = *(const Oop *)((const char *)(uintptr_t)blockOop + 8U + (size_t)FullClosureNumArgsIndex * 8U);
    if (!OOP_IS_SMI(naOop) || SMI_VAL(naOop) != 1) return 0U;
    if (ckind == 2) {
        /* ConstantBlockClosure1Arg (e.g. [ :k | 42 ]): k is guaranteed unused! */
        return 4U;
    }
    Oop cb = llvmir_delimcc_follow_fwd(*(const Oop *)((const char *)(uintptr_t)blockOop + 8U + (size_t)FullClosureCompiledBlockIndex * 8U));

    const uint8_t *base = NULL;
    size_t bcStart = 0U, endBytes = 0U;
    uint32_t nlits = 0U;
    if (!llvmir_delimcc_code_bounds(cb, &base, &bcStart, &endBytes, &nlits)) {
        return 0U;
    }
    Oop mhOop = *(const Oop *)((const char *)(uintptr_t)cb + SPUR_BASE_HEADER_SIZE);
    if ((SMI_VAL(mhOop) & 0x10000LL) != 0LL) {
        return 0U;
    }

    int refs_k = 0;
    int has_this_ctx = 0;
    int has_closure = 0;
    for (size_t pos = bcStart; pos < endBytes; ) {
        uint8_t op = base[pos];
        size_t step = (op < 224U) ? 1U : ((op < 248U) ? 2U : 3U);
        if (pos + step > endBytes) return 0U;
        if (op == 64U || op == 208U) {
            refs_k = 1;
        } else if ((op == 229U || op == 242U || op == 245U) && base[pos + 1U] == 0U) {
            refs_k = 1;
        } else if (op == 82U) {
            has_this_ctx = 1;
        } else if (op == 249U) {
            has_closure = 1;
        }
        pos += step;
    }

    uint32_t extraFlags = has_closure ? 32U : 0U;
    if (!refs_k && !has_this_ctx && !has_closure) {
        return 4U; /* Bit 2: kUnused */
    }
    if (has_this_ctx) {
        return extraFlags;
    }

    /* Abstract stack tagger for kEscapeOnly (and array-capture detection) */
    size_t codeSpan = endBytes;
    if (codeSpan > 512U) {
        return extraFlags;
    }
    int8_t depth_at[512];
    for (size_t i = 0U; i < codeSpan; i++) depth_at[i] = -1;
    depth_at[bcStart] = 0;

    uint8_t stk[64];
    int d = 0;
    uint32_t extA = 0U;
    int32_t extB = 0;
    int escapeOk = has_closure ? 0 : 1;
    int sawArrayCap = 0;

    Oop sselArr = (Oop)(*(const usqInt *)((const char *)(uintptr_t)GIV(specialObjectsOop) + 8U + (size_t)SpecialSelectors * 8U));

    for (size_t pos = bcStart; pos < endBytes; ) {
        if (d < 0) {
            d = (int)depth_at[pos];
            if (d < 0) {
                escapeOk = 0;
                break;
            }
            for (int i = 0; i < d; i++) stk[i] = 0U;
        } else if (depth_at[pos] >= 0) {
            if ((int)depth_at[pos] != d) {
                escapeOk = 0;
                break;
            }
            for (int i = 0; i < d; i++) {
                if (stk[i] != 0U) { escapeOk = 0; break; }
            }
        } else {
            depth_at[pos] = (int8_t)d;
        }

        uint8_t op = base[pos];
        size_t step = (op < 224U) ? 1U : ((op < 248U) ? 2U : 3U);
        uint8_t b1 = (step >= 2U) ? base[pos + 1U] : 0U;

        if (op == 224U) {
            extA = (extA << 8) | (uint32_t)b1;
            pos += 2U;
            continue;
        }
        if (op == 225U) {
            extB = (extB == 0 && b1 >= 128U) ? ((int32_t)b1 - 256) : ((extB << 8) | (int32_t)b1);
            pos += 2U;
            continue;
        }

        uint32_t curExtA = extA;
        int32_t  curExtB = extB;
        extA = 0U;
        extB = 0;

        if (op <= 63U || (op >= 65U && op <= 81U) || (op >= 226U && op <= 228U)
            || op == 232U || op == 233U || op == 251U) {
            if (d >= 62) { escapeOk = 0; break; }
            stk[d++] = 0U;
        } else if (op == 64U) {
            if (d >= 62) { escapeOk = 0; break; }
            stk[d++] = 1U;
        } else if (op == 229U) {
            if (d >= 62) { escapeOk = 0; break; }
            stk[d++] = (b1 == 0U && curExtA == 0U) ? 1U : 0U;
        } else if (op == 83U) { /* dup */
            if (d < 1 || d >= 62 || stk[d - 1] != 0U) { escapeOk = 0; break; }
            stk[d++] = 0U;
        } else if (op == 95U) { /* nop */
        } else if ((op >= 88U && op <= 91U) || op == 93U) {
            for (int i = 0; i < d; i++) if (stk[i] != 0U) escapeOk = 0;
            d = -1;
        } else if (op == 92U || op == 94U) {
            if (d < 1 || stk[d - 1] != 0U) { escapeOk = 0; }
            for (int i = 0; i < d - 1; i++) if (stk[i] != 0U) escapeOk = 0;
            d = -1;
        } else if ((op >= 96U && op <= 175U) || op == 234U || op == 235U) {
            int na = 0;
            Oop sel = 0;
            if (op >= 96U && op <= 127U) {
                uint32_t sidx = (uint32_t)(op - 96U);
                sel = *(const Oop *)((const char *)(uintptr_t)sselArr + 8U + (size_t)(sidx * 2U) * 8U);
                Oop naSmi = *(const Oop *)((const char *)(uintptr_t)sselArr + 8U + (size_t)(sidx * 2U + 1U) * 8U);
                na = OOP_IS_SMI(naSmi) ? (int)SMI_VAL(naSmi) : 0;
            } else if (op <= 143U) {
                na = 0;
                uint32_t lidx = (uint32_t)(op & 15U);
                if (lidx < nlits) sel = *(const Oop *)((const char *)(uintptr_t)cb + 16U + (size_t)lidx * 8U);
            } else if (op <= 159U) {
                na = 1;
                uint32_t lidx = (uint32_t)(op & 15U);
                if (lidx < nlits) sel = *(const Oop *)((const char *)(uintptr_t)cb + 16U + (size_t)lidx * 8U);
            } else if (op <= 175U) {
                na = 2;
                uint32_t lidx = (uint32_t)(op & 15U);
                if (lidx < nlits) sel = *(const Oop *)((const char *)(uintptr_t)cb + 16U + (size_t)lidx * 8U);
            } else {
                na = (int)(b1 & 7U) + (curExtB << 3);
                uint32_t lidx = (uint32_t)(b1 >> 3) + (curExtA << 5);
                if (lidx < nlits) sel = *(const Oop *)((const char *)(uintptr_t)cb + 16U + (size_t)lidx * 8U);
            }
            if (na < 0 || d < na + 1) { escapeOk = 0; break; }
            for (int i = d - na; i < d; i++) {
                if (stk[i] != 0U) escapeOk = 0;
            }
            if (stk[d - na - 1] != 0U) {
                if (op == 235U) {
                    escapeOk = 0;
                } else {
                    sel = llvmir_delimcc_follow_fwd(sel);
                    int okSend = (na == 1 && (op == 122U || llvmir_aot_sym_eq(sel, "value:", 6U) || llvmir_aot_sym_eq(sel, "cull:", 5U)))
                              || (na == 0 && (op == 121U || llvmir_aot_sym_eq(sel, "value", 5U)));
                    if (!okSend) escapeOk = 0;
                }
            }
            d = d - na;
            stk[d - 1] = 0U;
        } else if ((op >= 176U && op <= 183U) || op == 237U) {
            int32_t dist = (op == 237U) ? ((int32_t)b1 + (curExtB << 8)) : ((int32_t)(op & 7U) + 1);
            for (int i = 0; i < d; i++) if (stk[i] != 0U) escapeOk = 0;
            ptrdiff_t tgt = (ptrdiff_t)(pos + step) + (ptrdiff_t)dist;
            if (tgt < (ptrdiff_t)bcStart || tgt >= (ptrdiff_t)endBytes) { escapeOk = 0; break; }
            if (depth_at[tgt] >= 0 && (int)depth_at[tgt] != d) { escapeOk = 0; break; }
            depth_at[tgt] = (int8_t)d;
            d = -1;
        } else if ((op >= 184U && op <= 199U) || op == 238U || op == 239U) {
            if (d < 1 || stk[d - 1] != 0U) { escapeOk = 0; break; }
            d--;
            for (int i = 0; i < d; i++) if (stk[i] != 0U) escapeOk = 0;
            int32_t dist = (op >= 238U) ? ((int32_t)b1 + (curExtB << 8)) : ((int32_t)(op & 7U) + 1);
            ptrdiff_t tgt = (ptrdiff_t)(pos + step) + (ptrdiff_t)dist;
            if (tgt < (ptrdiff_t)bcStart || tgt >= (ptrdiff_t)endBytes) { escapeOk = 0; break; }
            if (depth_at[tgt] >= 0 && (int)depth_at[tgt] != d) { escapeOk = 0; break; }
            depth_at[tgt] = (int8_t)d;
        } else if ((op >= 200U && op <= 215U) || (op >= 240U && op <= 242U) || op == 253U) {
            if (d < 1) { escapeOk = 0; break; }
            if (stk[d - 1] != 0U || op == 208U || (op == 242U && b1 == 0U && curExtA == 0U)) {
                escapeOk = 0;
            }
            d--;
        } else if (op == 216U) { /* pop */
            if (d < 1) { escapeOk = 0; break; }
            d--;
        } else if ((op >= 243U && op <= 245U) || op == 252U) {
            if (d < 1) { escapeOk = 0; break; }
            if (stk[d - 1] != 0U || (op == 245U && b1 == 0U && curExtA == 0U)) {
                escapeOk = 0;
            }
        } else if (op == 231U) {
            int popVals = (b1 & 0x80U) != 0U;
            int cnt = (int)(b1 & 0x7FU);
            if (popVals) {
                if (d < cnt) { escapeOk = 0; break; }
                for (int i = d - cnt; i < d; i++) {
                    if (stk[i] != 0U) {
                        sawArrayCap = 1;
                        escapeOk = 0;
                    }
                }
                d -= cnt;
            }
            if (d >= 62) { escapeOk = 0; break; }
            stk[d++] = 0U;
        } else {
            escapeOk = 0;
            break;
        }
        pos += step;
    }

    if (sawArrayCap) extraFlags |= 64U;
    if (escapeOk && extraFlags == 0U) {
        return 8U; /* Bit 3: kEscapeOnly */
    }
    return extraFlags;
}

static void
llvmir_delimcc_prim_callcc_classify(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage || !llvmir_delimcc_is_direct_prim_call()) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    char *topFP = GIV(framePointer);
    char *sp    = GIV(stackPointer);
    curPage->headFP = topFP;
    curPage->headSP = sp;

    Oop delimitMethOop = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop promptOop      = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    Oop blockOop       = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));

    uint32_t blkMask = llvmir_delimcc_classify_callcc_block(blockOop);
    int needRawCheck = ((blkMask & 12U) == 0U);

    uint32_t hasDelimiter = 0U;
    uint32_t runsHandlerOrUnwind = 0U;
    int rawEligible = needRawCheck ? 1 : 0;
    uint32_t rawFramesCount = 0U;

    LLVMIRDelimccSliceBounds bounds;
    memset(&bounds, 0, sizeof(bounds));
    bounds.numPages = 0;

    StackPage *visitedPages[LLVMIR_DELIMCC_MAX_PAGES];
    int numVisited = 0;
    visitedPages[numVisited++] = curPage;

    StackPage *walkPage = curPage;
    char *cur = *(char **)(topFP + FoxSavedFP);
    char *curHotSP = NULL;
    char *curResumeIP = NULL;
    if (cur != NULL) {
        uint32_t topNumArgs = (uint32_t)byteAt((sqInt)(topFP + FoxIFrameFlags) + 1);
        int64_t topRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)topNumArgs * 8);
        curResumeIP = *(char **)(topFP + FoxCallerSavedIP);
        curHotSP    = topFP + topRcvrOff + 8;
        if (rawEligible) {
            bounds.pages[0]  = curPage;
            bounds.lowFP[0]  = cur;
            bounds.highFP[0] = curPage->baseFP;
            bounds.numPages  = 1;
        }
    }

    Oop divCtx = 0;
    int depth = 0;
    while (depth < 8192) {
        if (cur == NULL) {
            Oop baseCaller = *(Oop *)(walkPage->baseAddress);
            if (baseCaller == (Oop)GIV(nilObj)) {
                break;
            }
            if (llvmir_delimcc_is_married_ctx(baseCaller)) {
                char *nextFP = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)baseCaller + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
                StackPage *nextPage = stackPageFor(nextFP);
                if (!nextPage || nextPage->baseFP == NULL || nextPage->headFP != nextFP
                    || numVisited >= LLVMIR_DELIMCC_MAX_PAGES) {
                    rawEligible = 0;
                    break;
                }
                int cyc = 0;
                for (int i = 0; i < numVisited; i++) {
                    if (visitedPages[i] == nextPage) { cyc = 1; break; }
                }
                if (cyc) { rawEligible = 0; break; }
                visitedPages[numVisited++] = nextPage;
                walkPage    = nextPage;
                cur         = nextFP;
                curResumeIP = *(char **)(nextPage->headSP);
                curHotSP    = nextPage->headSP + 8;
                if (rawEligible) {
                    int bp = bounds.numPages++;
                    bounds.pages[bp]  = nextPage;
                    bounds.lowFP[bp]  = nextFP;
                    bounds.highFP[bp] = nextPage->baseFP;
                }
            } else {
                rawEligible = 0;
                divCtx = baseCaller;
                break;
            }
        }

        Oop mOop = *(Oop *)(cur + FoxMethod);
        int isDelim = llvmir_delimcc_is_delimiter_frame(*(Oop *)(cur + FoxIFReceiver), mOop, promptOop, delimitMethOop);
        if (!isDelim && llvmir_delimcc_method_is_unwind_or_handler(mOop)) {
            runsHandlerOrUnwind = 1U;
            rawEligible = 0;
        }
        if (rawEligible) {
            if (rawFramesCount >= LLVMIR_DELIMCC_MAX_RAW_FRAMES) {
                rawEligible = 0;
            } else {
                char *nextFP = *(char **)(cur + FoxSavedFP);
                int allowMarried = (cur == walkPage->headFP) || (nextFP == NULL) || isDelim;
                g_delimcc_raw_desc[rawFramesCount].fp           = cur;
                g_delimcc_raw_desc[rawFramesCount].hotSP        = curHotSP;
                g_delimcc_raw_desc[rawFramesCount].resumeIP     = curResumeIP;
                g_delimcc_raw_desc[rawFramesCount].allowMarried = (uint8_t)allowMarried;
                rawFramesCount++;
            }
        }
        if (isDelim) {
            hasDelimiter = 1U;
            if (rawEligible && bounds.numPages > 0) {
                bounds.highFP[bounds.numPages - 1] = cur;
            }
            break;
        }

        char *nextFP = *(char **)(cur + FoxSavedFP);
        if (nextFP != NULL) {
            uint32_t cNumArgs = (uint32_t)byteAt((sqInt)(cur + FoxIFrameFlags) + 1);
            int64_t cRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)cNumArgs * 8);
            curResumeIP = *(char **)(cur + FoxCallerSavedIP);
            curHotSP    = cur + cRcvrOff + 8;
        }
        cur = nextFP;
        depth++;
    }

    /* Continue scanning divorced Context tail if bottom pages were LRU-evicted */
    while (!hasDelimiter && divCtx != 0 && OOP_IS_PTR(divCtx) && divCtx != (Oop)GIV(nilObj) && depth++ < 8192) {
        divCtx = llvmir_delimcc_follow_fwd(divCtx);
        if (!llvmir_delimcc_is_ctx_oop(divCtx)) break;
        Oop rcvr = *(Oop *)((char *)(uintptr_t)divCtx + 8U + (size_t)ReceiverIndex * 8U);
        Oop meth = *(Oop *)((char *)(uintptr_t)divCtx + 8U + (size_t)MethodIndex * 8U);
        if (llvmir_delimcc_is_delimiter_frame(rcvr, meth, promptOop, delimitMethOop)) {
            hasDelimiter = 1U;
            break;
        }
        if (llvmir_delimcc_method_is_unwind_or_handler(meth)) {
            runsHandlerOrUnwind = 1U;
        }
        if (llvmir_delimcc_is_married_ctx(divCtx)) break;
        divCtx = *(Oop *)((char *)(uintptr_t)divCtx + 8U + (size_t)SenderIndex * 8U);
    }

    if (hasDelimiter && !runsHandlerOrUnwind && rawEligible && rawFramesCount >= 1U) {
        for (uint32_t k = 0U; k < rawFramesCount; k++) {
            if (!llvmir_delimcc_check_and_describe_raw_frame(g_delimcc_raw_desc[k].fp,
                                                             g_delimcc_raw_desc[k].hotSP,
                                                             g_delimcc_raw_desc[k].resumeIP,
                                                             (int)g_delimcc_raw_desc[k].allowMarried,
                                                             1, &bounds, NULL)) {
                rawEligible = 0;
                break;
            }
        }
    }

    uint32_t mask = blkMask;
    if (hasDelimiter) mask |= 1U;
    if (runsHandlerOrUnwind) mask |= 2U;
    if (hasDelimiter && !runsHandlerOrUnwind && rawEligible && rawFramesCount >= 1U) {
        mask |= 16U;
    }

    char *nsp = sp + (3 * 8);
    *(Oop *)nsp = SMI_FROM((int64_t)mask);
    GIV(stackPointer) = nsp;
}

static void
llvmir_delimcc_prim_capture_callcc_raw(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage || !llvmir_delimcc_is_direct_prim_call()) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    char *callccFP = GIV(framePointer);
    char *sp       = GIV(stackPointer);
    curPage->headFP = callccFP;
    curPage->headSP = sp;

    Oop outPairOop     = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop delimitMethOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    Oop promptOop      = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));
    if (outPairOop == 0 || !OOP_IS_PTR(outPairOop) || !isArray((sqInt)outPairOop)
        || numSlotsOf((sqInt)outPairOop) != 2 || isObjImmutable((sqInt)outPairOop)
        || delimitMethOop == 0 || !OOP_IS_PTR(delimitMethOop)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }

    LLVMIRDelimccSliceBounds bounds;
    memset(&bounds, 0, sizeof(bounds));
    bounds.numPages = 0;

    StackPage *visitedPages[LLVMIR_DELIMCC_MAX_PAGES];
    int numVisited = 0;
    visitedPages[numVisited++] = curPage;

    StackPage *walkPage = curPage;
    char *cur = *(char **)(callccFP + FoxSavedFP);
    char *curHotSP = NULL;
    char *curResumeIP = NULL;
    if (cur != NULL) {
        uint32_t callccNumArgs = (uint32_t)byteAt((sqInt)(callccFP + FoxIFrameFlags) + 1);
        int64_t callccRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)callccNumArgs * 8);
        curResumeIP = *(char **)(callccFP + FoxCallerSavedIP);
        curHotSP    = callccFP + callccRcvrOff + 8;
        bounds.pages[0]  = curPage;
        bounds.lowFP[0]  = cur;
        bounds.highFP[0] = curPage->baseFP;
        bounds.numPages  = 1;
    }

    uint32_t nframes = 0U;
    int foundDelim = 0;

    while (1) {
        if (cur == NULL) {
            Oop baseCaller = *(Oop *)(walkPage->baseAddress);
            if (baseCaller == (Oop)GIV(nilObj)) {
                GIV(primFailCode) = PrimErrNotFound;
                return;
            }
            if (!llvmir_delimcc_is_married_ctx(baseCaller) || numVisited >= LLVMIR_DELIMCC_MAX_PAGES) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            char *nextFP = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)baseCaller + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
            StackPage *nextPage = stackPageFor(nextFP);
            if (!nextPage || nextPage->baseFP == NULL || nextPage->headFP != nextFP) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            for (int i = 0; i < numVisited; i++) {
                if (visitedPages[i] == nextPage) {
                    GIV(primFailCode) = PrimErrGenericFailure;
                    return;
                }
            }
            visitedPages[numVisited++] = nextPage;
            walkPage    = nextPage;
            cur         = nextFP;
            curResumeIP = *(char **)(nextPage->headSP);
            curHotSP    = nextPage->headSP + 8;
            int bp = bounds.numPages++;
            bounds.pages[bp]  = nextPage;
            bounds.lowFP[bp]  = nextFP;
            bounds.highFP[bp] = nextPage->baseFP;
        }

        Oop mOop = *(Oop *)(cur + FoxMethod);
        int isDelim = llvmir_delimcc_is_delimiter_frame(*(Oop *)(cur + FoxIFReceiver), mOop, promptOop, delimitMethOop);
        if (nframes >= LLVMIR_DELIMCC_MAX_RAW_FRAMES) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
        char *nextFP = *(char **)(cur + FoxSavedFP);
        int allowMarried = (cur == walkPage->headFP) || (nextFP == NULL) || isDelim;
        g_delimcc_raw_desc[nframes].fp           = cur;
        g_delimcc_raw_desc[nframes].hotSP        = curHotSP;
        g_delimcc_raw_desc[nframes].resumeIP     = curResumeIP;
        g_delimcc_raw_desc[nframes].allowMarried = (uint8_t)allowMarried;
        nframes++;

        if (isDelim) {
            foundDelim = 1;
            if (bounds.numPages > 0) {
                bounds.highFP[bounds.numPages - 1] = cur;
            }
            break;
        }

        if (nextFP != NULL) {
            uint32_t cNumArgs = (uint32_t)byteAt((sqInt)(cur + FoxIFrameFlags) + 1);
            int64_t cRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)cNumArgs * 8);
            curResumeIP = *(char **)(cur + FoxCallerSavedIP);
            curHotSP    = cur + cRcvrOff + 8;
        }
        cur = nextFP;
    }

    if (!foundDelim || nframes == 0U) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    uint32_t totalOops = 0U;
    for (uint32_t k = 0U; k < nframes; k++) {
        if (!llvmir_delimcc_check_and_describe_raw_frame(g_delimcc_raw_desc[k].fp,
                                                         g_delimcc_raw_desc[k].hotSP,
                                                         g_delimcc_raw_desc[k].resumeIP,
                                                         (int)g_delimcc_raw_desc[k].allowMarried,
                                                         1, &bounds,
                                                         &g_delimcc_raw_desc[k])) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
        totalOops += 3U + g_delimcc_raw_desc[k].numArgs + g_delimcc_raw_desc[k].numBelow;
    }

    Oop oopsOop = (Oop)instantiateClassindexableSize(splObj(ClassArray), (sqInt)totalOops);
    if (!oopsOop) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    outPairOop = llvmir_delimcc_follow_fwd(*(Oop *)GIV(stackPointer));
    storePointerofObjectwithValue(0, (sqInt)outPairOop, (sqInt)oopsOop);

    Oop metaOop = (Oop)instantiateClassindexableSize(splObj(ClassByteArray), (sqInt)(nframes * 16U));
    if (!metaOop) {
        outPairOop = llvmir_delimcc_follow_fwd(*(Oop *)GIV(stackPointer));
        storePointerofObjectwithValue(0, (sqInt)outPairOop, GIV(nilObj));
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    sp         = GIV(stackPointer);
    outPairOop = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    oopsOop    = llvmir_delimcc_follow_fwd((Oop)fetchPointerofObject(0, (sqInt)outPairOop));
    storePointerofObjectwithValue(1, (sqInt)outPairOop, (sqInt)metaOop);

    llvmir_delimcc_pack_raw_frames(nframes, oopsOop, metaOop);

    char *nsp = sp + (3 * 8);
    *(Oop *)nsp = outPairOop;
    GIV(stackPointer) = nsp;
}

static void
llvmir_delimcc_prim_reenter_callcc_raw(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 5) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    StackPage *curPage = GIV(stackPage);
    if (!curPage
        || !llvmir_delimcc_is_direct_prim_call()
        || !llvmir_delimcc_eden_has_headroom(64U * 512U)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }
    char *startFP = GIV(framePointer);
    char *sp      = GIV(stackPointer);
    curPage->headFP = startFP;
    curPage->headSP = sp;

    Oop retVal         = llvmir_delimcc_follow_fwd(*(Oop *)sp);
    Oop delimitMethOop = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 8));
    Oop promptOop      = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 16));
    Oop metaOop        = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 24));
    Oop oopsOop        = llvmir_delimcc_follow_fwd(*(Oop *)(sp + 32));
    if (delimitMethOop == 0 || !OOP_IS_PTR(delimitMethOop)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }

    uint32_t nframes = 0U;
    if (!llvmir_delimcc_validate_raw_template(oopsOop, metaOop, &nframes)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if ((int)(nframes / 36U) + 4 > (int)GIV(numStackPages)) {
        GIV(primFailCode) = PrimErrGenericFailure;
        return;
    }

    StackPage *abandonedPages[LLVMIR_DELIMCC_MAX_PAGES];
    int numAbandoned = 0;
    abandonedPages[numAbandoned++] = curPage;

    StackPage *walkPage  = curPage;
    char *cur            = startFP;
    char *delimFP        = NULL;
    StackPage *delimPage = NULL;
    int depth            = 0;

    while (1) {
        if (cur == NULL) {
            Oop baseCaller = *(Oop *)(walkPage->baseAddress);
            if (baseCaller == (Oop)GIV(nilObj)) {
                GIV(primFailCode) = PrimErrNotFound;
                return;
            }
            if (!llvmir_delimcc_is_married_ctx(baseCaller) || numAbandoned >= LLVMIR_DELIMCC_MAX_PAGES) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            char *nextFP = (char *)(uintptr_t)((*(Oop *)((char *)(uintptr_t)baseCaller + SPUR_BASE_HEADER_SIZE)) & ~1ULL);
            StackPage *nextPage = stackPageFor(nextFP);
            if (!nextPage || nextPage->baseFP == NULL || nextPage->headFP != nextFP) {
                GIV(primFailCode) = PrimErrGenericFailure;
                return;
            }
            for (int i = 0; i < numAbandoned; i++) {
                if (abandonedPages[i] == nextPage) {
                    GIV(primFailCode) = PrimErrGenericFailure;
                    return;
                }
            }
            abandonedPages[numAbandoned++] = nextPage;
            walkPage = nextPage;
            cur      = nextFP;
        }
        if (llvmir_delimcc_is_delimiter_frame(*(Oop *)(cur + FoxIFReceiver),
                                              *(Oop *)(cur + FoxMethod),
                                              promptOop, delimitMethOop)) {
            delimFP   = cur;
            delimPage = walkPage;
            break;
        }
        if (llvmir_delimcc_method_is_unwind_or_handler(*(Oop *)(cur + FoxMethod))) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
        cur = *(char **)(cur + FoxSavedFP);
        depth++;
        if (depth > LLVMIR_DELIMCC_MAX_SLICE_FRMS) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
    }

    char *delimCallerFP = *(char **)(delimFP + FoxSavedFP);
    Oop delimCallerCtx = 0;
    if (delimCallerFP == NULL) {
        Oop baseCtx = *(Oop *)(delimPage->baseAddress);
        if (baseCtx == (Oop)GIV(nilObj) || !llvmir_delimcc_is_ctx_oop(baseCtx)) {
            GIV(primFailCode) = PrimErrGenericFailure;
            return;
        }
        delimCallerCtx = baseCtx;
    }

    markStackPageMostRecentlyUsed(delimPage);

    /* Retire any fully abandoned pages strictly above delimPage */
    for (int i = 0; i < numAbandoned - 1; i++) {
        llvmir_delimcc_retire_abandoned_page(abandonedPages[i]);
    }

    /* Pop [delimFP .. delimPage->headFP] off delimPage down to delimCallerCtx */
    if (delimCallerFP == NULL) {
        llvmir_delimcc_retire_abandoned_page(delimPage);
    } else {
        uint32_t delimNumArgs = (uint32_t)byteAt((sqInt)(delimFP + FoxIFrameFlags) + 1);
        int64_t delimRcvrOff = (FoxCallerSavedIP + 8) + ((int64_t)delimNumArgs * 8);
        char *delimRetIP = *(char **)(delimFP + FoxCallerSavedIP);

        int hasMarriedAbove = 0;
        for (char *f = delimPage->headFP; f != NULL && f != delimCallerFP; f = *(char **)(f + FoxSavedFP)) {
            if (byteAt((sqInt)(f + FoxIFrameFlags) + 2) != 0) {
                hasMarriedAbove = 1;
                break;
            }
        }
        delimCallerCtx = (byteAt((sqInt)(delimCallerFP + FoxIFrameFlags) + 2) != 0)
            ? *(Oop *)(delimCallerFP + FoxThisContext)
            : (Oop)marryFrameSP(delimCallerFP, delimFP + delimRcvrOff + 8);
        if (hasMarriedAbove) {
            StackPage *tmpPage = newStackPage();
            moveFramesInthroughtoPage(delimPage, delimFP, tmpPage);
            llvmir_delimcc_retire_abandoned_page(tmpPage);
        } else {
            delimPage->headFP = delimCallerFP;
            delimPage->headSP = delimFP + delimRcvrOff;
            *(char **)(delimPage->headSP) = delimRetIP;
        }
        markStackPageMostRecentlyUsed(delimPage);
    }

    llvmir_delimcc_unpack_raw_slice_onto(oopsOop, metaOop, nframes, delimCallerCtx, retVal);
}

/* =========================================================================
 * Built-In Module 'MatrixVM' Named Primitives (Native x86-64/AArch64 + WebAssembly)
 *   Column-major Spur64 Float32Array (fmt 10..11) & Float64Array (fmt 9)
 *   backed by build-time Clang/LLVM `@llvm.matrix.*` leaf kernels in simd_prims.c.
 *
 *   Every matrix operation taking tuple `(out, arg1, ..., argM)` (N = M + 1 items)
 *   supports BOTH:
 *     - Utility/class-side calls (`argumentCount == N`, receiver ignored and replaced by `out`), and
 *     - Receiver-oriented calls on `out` (`argumentCount == N - 1`, `out` is receiver at `sp + (N-1)*8`).
 * ========================================================================= */
#define LLVMIR_MATRIX_STR_EQ(p, len, lit) \
    ((size_t)(len) == (sizeof(lit) - 1U) && memcmp((p), (lit), sizeof(lit) - 1U) == 0)

static inline Oop
llvmir_matrix_follow_fwd(Oop o)
{
    for (int hop = 0; hop < 8 && o != 0 && OOP_IS_PTR(o); hop++) {
        uint32_t ci = (*(const uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
        if (ci != SPUR_FWD_PUN) break;
        o = *(const Oop *)((const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    }
    return o;
}

/* Strict Spur64 Float32Array & Float64Array classIndex cache (Native + WebAssembly,
 * independent of LLVM_IR_AOT, invalidated automatically on every become: via g_become_epoch).
 * Rejects WordArray, IntegerArray, Bitmap, WideString, WideSymbol, and DoubleWordArray. */
static uint32_t g_matrix_f32_ci = 0U;
static uint64_t g_matrix_f32_ep = 0ULL;
static uint32_t g_matrix_f64_ci = 0U;
static uint64_t g_matrix_f64_ep = 0ULL;

static __attribute__((noinline)) int
llvmir_matrix_verify_float_array_ci(uint32_t ci, sqInt spl_idx,
                                    uint32_t fmt_min, uint32_t fmt_max,
                                    const char *cls_name, size_t cls_name_len,
                                    uint32_t *cache_ci, uint64_t *cache_ep)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (ci <= SPUR_FWD_PUN || ci >= 0x400000U || !GIV(nilObj)) return 0;
    Oop cls = llvmir_matrix_follow_fwd((Oop)classOrNilAtIndex((sqInt)ci));
    if (cls == 0 || !OOP_IS_PTR(cls) || cls == (Oop)GIV(nilObj)) return 0;
    uint32_t ch = *(const uint32_t *)(uintptr_t)cls;
    if ((ch & 0x3FFFF7U) == 0U) return 0;
    uint32_t cfmt = (ch >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (cfmt > 5U) return 0;
    uint8_t cns = *(const uint8_t *)((const char *)(uintptr_t)cls + 7U);
    if (cns < 7U) return 0;
    uint32_t cls_hash = (*(const uint32_t *)((const char *)(uintptr_t)cls + 4U)) & SPUR_CLASS_INDEX_MASK;
    if (cls_hash != ci) return 0;
    uint64_t spec = *(const uint64_t *)((const char *)(uintptr_t)cls + 8U + (size_t)InstanceSpecificationIndex * 8U);
    if (!OOP_IS_SMI(spec)) return 0;
    uint32_t inst_fmt = (uint32_t)((spec >> 19) & SPUR_FORMAT_MASK);
    uint32_t nfixed   = (uint32_t)((spec >> 3) & 0xFFFFULL);
    if (inst_fmt < fmt_min || inst_fmt > fmt_max || nfixed != 0U) return 0;

    Oop name_sym = llvmir_matrix_follow_fwd(*(const Oop *)((const char *)(uintptr_t)cls + 8U + 6U * 8U));
    int name_ok = llvmir_aot_sym_eq(name_sym, cls_name, cls_name_len);
    if (!name_ok) {
        /* Fallback if specialObjectsArray explicitly binds this exact class object */
        Oop spl = (Oop)GIV(specialObjectsOop);
        if (spl != 0 && OOP_IS_PTR(spl) && spl_idx >= 0) {
            uint64_t sns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)spl + 7U);
            if (sns == 255ULL) sns = (*(const uint64_t *)((const char *)(uintptr_t)spl - 8U)) & 0x00FFFFFFFFFFFFFFULL;
            if ((uint64_t)spl_idx < sns) {
                Oop spl_cls = llvmir_matrix_follow_fwd(*(const Oop *)((const char *)(uintptr_t)spl + 8U + (size_t)spl_idx * 8U));
                if (spl_cls == cls) name_ok = 1;
            }
        }
    }
    if (!name_ok) return 0;

    *cache_ci = ci;
    *cache_ep = g_become_epoch;
    return 1;
}

static inline int
llvmir_matrix_f32_buf(Oop *io_oop, float **out_ptr, int64_t *out_len, int *out_immut)
{
    Oop o = llvmir_matrix_follow_fwd(*io_oop);
    *io_oop = o;
    float *ptr = llvmir_prim_words32_data(o, out_len);
    if (!ptr) return 0;
    uint32_t h  = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (__builtin_expect(ci != g_matrix_f32_ci || g_matrix_f32_ep != g_become_epoch, 0)) {
        if (!llvmir_matrix_verify_float_array_ci(ci, SPUR_CLASS_FLOAT32ARRAY_SPL_IDX,
                                                 10U, 11U, "Float32Array", 12U,
                                                 &g_matrix_f32_ci, &g_matrix_f32_ep)) {
            return 0;
        }
    }
    *out_ptr = ptr;
    if (out_immut) *out_immut = ((h & SPUR_IMMUTABLE_BIT) != 0U) ? 1 : 0;
    return 1;
}

static inline int
llvmir_matrix_f64_buf(Oop *io_oop, double **out_ptr, int64_t *out_len, int *out_immut)
{
    Oop o = llvmir_matrix_follow_fwd(*io_oop);
    *io_oop = o;
    double *ptr = llvmir_prim_words64_data(o, out_len);
    if (!ptr) return 0;
    uint32_t h  = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (__builtin_expect(ci != g_matrix_f64_ci || g_matrix_f64_ep != g_become_epoch, 0)) {
        if (!llvmir_matrix_verify_float_array_ci(ci, SPUR_CLASS_FLOAT64ARRAY_SPL_IDX,
                                                 9U, 9U, "Float64Array", 12U,
                                                 &g_matrix_f64_ci, &g_matrix_f64_ep)) {
            return 0;
        }
    }
    *out_ptr = ptr;
    if (out_immut) *out_immut = ((h & SPUR_IMMUTABLE_BIT) != 0U) ? 1 : 0;
    return 1;
}

static inline int
llvmir_matrix_extract_double(Oop o, double *out_val)
{
    o = llvmir_matrix_follow_fwd(o);
    if (OOP_IS_SMI(o)) {
        *out_val = (double)SMI_VAL(o);
        return 1;
    }
    return llvmir_prim_extract_double(o, out_val);
}

static inline int
llvmir_matrix_extract_nonneg_i64(Oop o, int64_t *out_val)
{
    o = llvmir_matrix_follow_fwd(o);
    if (!OOP_IS_SMI(o)) return 0;
    int64_t v = SMI_VAL(o);
    if (v < 0) return 0;
    *out_val = v;
    return 1;
}

static inline int
llvmir_matrix_extract_bool(Oop o, Oop true_o, Oop false_o, int32_t *out_val)
{
    o = llvmir_matrix_follow_fwd(o);
    if (o == true_o)  { *out_val = 1; return 1; }
    if (o == false_o) { *out_val = 0; return 1; }
    if (OOP_IS_SMI(o)) {
        int64_t v = SMI_VAL(o);
        if (v == 0 || v == 1) {
            *out_val = (int32_t)v;
            return 1;
        }
    }
    return 0;
}

static void
llvmir_matrix_prim_fixed_binop_f32(int64_t min_out, int64_t min_a, int64_t min_b,
                                   void (*kernel)(float *, const float *, const float *))
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 3 && ac != 2) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp  = GIV(stackPointer);
    Oop b_o   = *(const Oop *)sp;
    Oop a_o   = *(const Oop *)(sp + 8U);
    Oop out_o = *(const Oop *)(sp + 16U);
    float *out_p = NULL, *a_p = NULL, *b_p = NULL;
    int64_t out_len = 0, a_len = 0, b_len = 0;
    int out_immut = 0;
    if (!llvmir_matrix_f32_buf(&out_o, &out_p, &out_len, &out_immut)
        || !llvmir_matrix_f32_buf(&a_o, &a_p, &a_len, NULL)
        || !llvmir_matrix_f32_buf(&b_o, &b_p, &b_len, NULL)
        || out_len < min_out || a_len < min_a || b_len < min_b) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (out_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    kernel(out_p, a_p, b_p);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = out_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_fixed_binop_f64(int64_t min_out, int64_t min_a, int64_t min_b,
                                   void (*kernel)(double *, const double *, const double *))
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 3 && ac != 2) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp  = GIV(stackPointer);
    Oop b_o   = *(const Oop *)sp;
    Oop a_o   = *(const Oop *)(sp + 8U);
    Oop out_o = *(const Oop *)(sp + 16U);
    double *out_p = NULL, *a_p = NULL, *b_p = NULL;
    int64_t out_len = 0, a_len = 0, b_len = 0;
    int out_immut = 0;
    if (!llvmir_matrix_f64_buf(&out_o, &out_p, &out_len, &out_immut)
        || !llvmir_matrix_f64_buf(&a_o, &a_p, &a_len, NULL)
        || !llvmir_matrix_f64_buf(&b_o, &b_p, &b_len, NULL)
        || out_len < min_out || a_len < min_a || b_len < min_b) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (out_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    kernel(out_p, a_p, b_p);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = out_o;
    GIV(stackPointer) = nsp;
}

static void llvmir_matrix_prim_mat2x2_mul_f32(void) { llvmir_matrix_prim_fixed_binop_f32(4, 4, 4, llvmir_simd_mat2x2_mul_f32); }
static void llvmir_matrix_prim_mat2x2_mul_f64(void) { llvmir_matrix_prim_fixed_binop_f64(4, 4, 4, llvmir_simd_mat2x2_mul_f64); }
static void llvmir_matrix_prim_mat3x3_mul_f32(void) { llvmir_matrix_prim_fixed_binop_f32(9, 9, 9, llvmir_simd_mat3x3_mul_f32); }
static void llvmir_matrix_prim_mat3x3_mul_f64(void) { llvmir_matrix_prim_fixed_binop_f64(9, 9, 9, llvmir_simd_mat3x3_mul_f64); }
static void llvmir_matrix_prim_mat4x4_mul_f32(void) { llvmir_matrix_prim_fixed_binop_f32(16, 16, 16, llvmir_simd_mat4x4_mul_f32); }
static void llvmir_matrix_prim_mat4x4_mul_f64(void) { llvmir_matrix_prim_fixed_binop_f64(16, 16, 16, llvmir_simd_mat4x4_mul_f64); }
static void llvmir_matrix_prim_mat4x4_vec_mul_f32(void) { llvmir_matrix_prim_fixed_binop_f32(4, 16, 4, llvmir_simd_mat4x4_vec_mul_f32); }
static void llvmir_matrix_prim_mat4x4_vec_mul_f64(void) { llvmir_matrix_prim_fixed_binop_f64(4, 16, 4, llvmir_simd_mat4x4_vec_mul_f64); }

static void
llvmir_matrix_prim_mat4x4_transpose_f32(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 2 && ac != 1) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp  = GIV(stackPointer);
    Oop a_o   = *(const Oop *)sp;
    Oop out_o = *(const Oop *)(sp + 8U);
    float *out_p = NULL, *a_p = NULL;
    int64_t out_len = 0, a_len = 0;
    int out_immut = 0;
    if (!llvmir_matrix_f32_buf(&out_o, &out_p, &out_len, &out_immut)
        || !llvmir_matrix_f32_buf(&a_o, &a_p, &a_len, NULL)
        || out_len < 16 || a_len < 16) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (out_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    llvmir_simd_mat4x4_transpose_f32(out_p, a_p);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = out_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_mat4x4_transpose_f64(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 2 && ac != 1) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp  = GIV(stackPointer);
    Oop a_o   = *(const Oop *)sp;
    Oop out_o = *(const Oop *)(sp + 8U);
    double *out_p = NULL, *a_p = NULL;
    int64_t out_len = 0, a_len = 0;
    int out_immut = 0;
    if (!llvmir_matrix_f64_buf(&out_o, &out_p, &out_len, &out_immut)
        || !llvmir_matrix_f64_buf(&a_o, &a_p, &a_len, NULL)
        || out_len < 16 || a_len < 16) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (out_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    llvmir_simd_mat4x4_transpose_f64(out_p, a_p);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = out_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_mat_transpose_f32(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 4 && ac != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp   = GIV(stackPointer);
    Oop cols_o = *(const Oop *)sp;
    Oop rows_o = *(const Oop *)(sp + 8U);
    Oop a_o    = *(const Oop *)(sp + 16U);
    Oop out_o  = *(const Oop *)(sp + 24U);
    float *out_p = NULL, *a_p = NULL;
    int64_t out_len = 0, a_len = 0, rows = 0, cols = 0, total = 0;
    int out_immut = 0;
    if (!llvmir_matrix_f32_buf(&out_o, &out_p, &out_len, &out_immut)
        || !llvmir_matrix_f32_buf(&a_o, &a_p, &a_len, NULL)
        || !llvmir_matrix_extract_nonneg_i64(rows_o, &rows)
        || !llvmir_matrix_extract_nonneg_i64(cols_o, &cols)
        || __builtin_mul_overflow(rows, cols, &total)
        || total > out_len || total > a_len
        || (out_o == a_o && rows != cols)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (out_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    llvmir_simd_mat_transpose_f32(out_p, a_p, rows, cols);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = out_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_mat_transpose_f64(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 4 && ac != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp   = GIV(stackPointer);
    Oop cols_o = *(const Oop *)sp;
    Oop rows_o = *(const Oop *)(sp + 8U);
    Oop a_o    = *(const Oop *)(sp + 16U);
    Oop out_o  = *(const Oop *)(sp + 24U);
    double *out_p = NULL, *a_p = NULL;
    int64_t out_len = 0, a_len = 0, rows = 0, cols = 0, total = 0;
    int out_immut = 0;
    if (!llvmir_matrix_f64_buf(&out_o, &out_p, &out_len, &out_immut)
        || !llvmir_matrix_f64_buf(&a_o, &a_p, &a_len, NULL)
        || !llvmir_matrix_extract_nonneg_i64(rows_o, &rows)
        || !llvmir_matrix_extract_nonneg_i64(cols_o, &cols)
        || __builtin_mul_overflow(rows, cols, &total)
        || total > out_len || total > a_len
        || (out_o == a_o && rows != cols)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (out_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    llvmir_simd_mat_transpose_f64(out_p, a_p, rows, cols);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = out_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_gemm_f32(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 10 && ac != 9) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp      = GIV(stackPointer);
    Oop trans_b_o = *(const Oop *)sp;
    Oop trans_a_o = *(const Oop *)(sp + 8U);
    Oop beta_o    = *(const Oop *)(sp + 16U);
    Oop alpha_o   = *(const Oop *)(sp + 24U);
    Oop k_o       = *(const Oop *)(sp + 32U);
    Oop n_o       = *(const Oop *)(sp + 40U);
    Oop m_o       = *(const Oop *)(sp + 48U);
    Oop b_o       = *(const Oop *)(sp + 56U);
    Oop a_o       = *(const Oop *)(sp + 64U);
    Oop c_o       = *(const Oop *)(sp + 72U);

    float *c_p = NULL, *a_p = NULL, *b_p = NULL;
    int64_t c_len = 0, a_len = 0, b_len = 0;
    int64_t m = 0, n = 0, k = 0, mk = 0, kn = 0, mn = 0;
    double alpha_d = 0.0, beta_d = 0.0;
    int32_t trans_a = 0, trans_b = 0;
    int c_immut = 0;
    Oop true_o  = (Oop)GIV(trueObj);
    Oop false_o = (Oop)GIV(falseObj);

    if (!llvmir_matrix_f32_buf(&c_o, &c_p, &c_len, &c_immut)
        || !llvmir_matrix_f32_buf(&a_o, &a_p, &a_len, NULL)
        || !llvmir_matrix_f32_buf(&b_o, &b_p, &b_len, NULL)
        || c_o == a_o || c_o == b_o
        || !llvmir_matrix_extract_nonneg_i64(m_o, &m)
        || !llvmir_matrix_extract_nonneg_i64(n_o, &n)
        || !llvmir_matrix_extract_nonneg_i64(k_o, &k)
        || __builtin_mul_overflow(m, k, &mk)
        || __builtin_mul_overflow(k, n, &kn)
        || __builtin_mul_overflow(m, n, &mn)
        || mk > a_len || kn > b_len || mn > c_len
        || !llvmir_matrix_extract_double(alpha_o, &alpha_d)
        || !llvmir_matrix_extract_double(beta_o, &beta_d)
        || !llvmir_matrix_extract_bool(trans_a_o, true_o, false_o, &trans_a)
        || !llvmir_matrix_extract_bool(trans_b_o, true_o, false_o, &trans_b)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (c_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    llvmir_simd_gemm_f32(c_p, a_p, b_p, m, n, k, (float)alpha_d, (float)beta_d, trans_a, trans_b);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = c_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_gemm_f64(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 10 && ac != 9) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *sp      = GIV(stackPointer);
    Oop trans_b_o = *(const Oop *)sp;
    Oop trans_a_o = *(const Oop *)(sp + 8U);
    Oop beta_o    = *(const Oop *)(sp + 16U);
    Oop alpha_o   = *(const Oop *)(sp + 24U);
    Oop k_o       = *(const Oop *)(sp + 32U);
    Oop n_o       = *(const Oop *)(sp + 40U);
    Oop m_o       = *(const Oop *)(sp + 48U);
    Oop b_o       = *(const Oop *)(sp + 56U);
    Oop a_o       = *(const Oop *)(sp + 64U);
    Oop c_o       = *(const Oop *)(sp + 72U);

    double *c_p = NULL, *a_p = NULL, *b_p = NULL;
    int64_t c_len = 0, a_len = 0, b_len = 0;
    int64_t m = 0, n = 0, k = 0, mk = 0, kn = 0, mn = 0;
    double alpha_d = 0.0, beta_d = 0.0;
    int32_t trans_a = 0, trans_b = 0;
    int c_immut = 0;
    Oop true_o  = (Oop)GIV(trueObj);
    Oop false_o = (Oop)GIV(falseObj);

    if (!llvmir_matrix_f64_buf(&c_o, &c_p, &c_len, &c_immut)
        || !llvmir_matrix_f64_buf(&a_o, &a_p, &a_len, NULL)
        || !llvmir_matrix_f64_buf(&b_o, &b_p, &b_len, NULL)
        || c_o == a_o || c_o == b_o
        || !llvmir_matrix_extract_nonneg_i64(m_o, &m)
        || !llvmir_matrix_extract_nonneg_i64(n_o, &n)
        || !llvmir_matrix_extract_nonneg_i64(k_o, &k)
        || __builtin_mul_overflow(m, k, &mk)
        || __builtin_mul_overflow(k, n, &kn)
        || __builtin_mul_overflow(m, n, &mn)
        || mk > a_len || kn > b_len || mn > c_len
        || !llvmir_matrix_extract_double(alpha_o, &alpha_d)
        || !llvmir_matrix_extract_double(beta_o, &beta_d)
        || !llvmir_matrix_extract_bool(trans_a_o, true_o, false_o, &trans_a)
        || !llvmir_matrix_extract_bool(trans_b_o, true_o, false_o, &trans_b)) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (c_immut) {
        GIV(primFailCode) = PrimErrNoModification;
        return;
    }
    llvmir_simd_gemm_f64(c_p, a_p, b_p, m, n, k, alpha_d, beta_d, trans_a, trans_b);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = c_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_matrix_prim_info(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 0) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    sqInt arr = instantiateClassindexableSize(splObj(ClassArray), 3);
    if (!arr) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    pushRemappableOop(arr);
    sqInt mod_str = instantiateClassindexableSize(splObj(ClassByteString), 8);
    arr = popRemappableOop();
    if (!mod_str) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    memcpy((char *)(uintptr_t)mod_str + SPUR_BASE_HEADER_SIZE, "MatrixVM", 8U);
    storePointerofObjectwithValue(0, arr, (sqInt)(((uint64_t)1ULL << 3) | 1ULL));
    storePointerofObjectwithValue(1, arr, mod_str);
    storePointerofObjectwithValue(2, arr, GIV(trueObj));
    *(Oop *)GIV(stackPointer) = (Oop)arr;
}

/* =========================================================================
 * Stage 3 SIMD Interceptors: BitBltPlugin, Matrix2x3Plugin, LargeIntegers
 *   + Built-In Module 'SimdBulkVM' Named Primitives (Native + WebAssembly)
 * ========================================================================= */
static void (*g_simd_orig_bitblt_copy_bits)(void)     = NULL;
static void (*g_simd_orig_m23_transform_point)(void)  = NULL;
static void (*g_simd_orig_m23_transform_rect)(void)   = NULL;
static void (*g_simd_orig_m23_compose)(void)          = NULL;
static void (*g_simd_orig_m23_is_identity)(void)      = NULL;
static void (*g_simd_orig_m23_is_pure_trans)(void)    = NULL;
static void (*g_simd_orig_li_cmp)(void)               = NULL;
static void (*g_simd_orig_li_add)(void)               = NULL;
static void (*g_simd_orig_li_sub)(void)               = NULL;
static void (*g_simd_orig_li_mul_neg)(void)           = NULL;
static void (*g_simd_orig_li_bitand)(void)            = NULL;
static void (*g_simd_orig_li_bitor)(void)             = NULL;
static void (*g_simd_orig_li_bitxor)(void)            = NULL;

static inline int
llvmir_simd_is_ptrs_min_slots(Oop o, uint64_t min_slots, const Oop **out_slots)
{
    if (o == 0 || !OOP_IS_PTR(o)) return 0;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 1U || fmt > 5U) return 0;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)o + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)o - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    if (ns < min_slots) return 0;
    if (out_slots) *out_slots = (const Oop *)((const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    return 1;
}

static inline int
llvmir_simd_words32_u32(Oop o, uint32_t **out_ptr, int64_t *out_len, int *out_immut)
{
    if (o == 0 || !OOP_IS_PTR(o)) return 0;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci <= SPUR_FWD_PUN) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 10U || fmt > 11U) return 0;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)o + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)o - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    *out_ptr = (uint32_t *)((char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    *out_len = (ns == 0ULL) ? 0 : (int64_t)((ns << 1) - (uint64_t)(fmt & 1U));
    if (out_immut) *out_immut = ((h & SPUR_IMMUTABLE_BIT) != 0U) ? 1 : 0;
    return 1;
}

static inline int
llvmir_bb_coord_or_nil(Oop o, Oop nil_o, int64_t def_val, int64_t *out_v)
{
    if (o == nil_o) {
        *out_v = def_val;
        return 1;
    }
    if (!OOP_IS_SMI(o)) return 0;
    int64_t v = SMI_VAL(o);
    if (v < -0x20000000LL || v > 0x20000000LL) return 0;
    *out_v = v;
    return 1;
}

static void
llvmir_simd_prim_bitblt_copy_bits(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 0) {
        char *sp = GIV(stackPointer);
        Oop bb_o = *(const Oop *)sp;
        const Oop *bb_s = NULL;
        if (llvmir_simd_is_ptrs_min_slots(bb_o, 15ULL, &bb_s) && OOP_IS_SMI(bb_s[3])) {
            int64_t rule = SMI_VAL(bb_s[3]);
            if (rule == 0 || rule == 3 || rule == 15 || rule == 34) {
                Oop nil_o     = (Oop)GIV(nilObj);
                Oop dst_form  = bb_s[0];
                Oop src_form  = bb_s[1];
                Oop half_form = bb_s[2];
                Oop cmap_o    = bb_s[14];
                const Oop *df_s = NULL;
                uint32_t *dst_p = NULL;
                int64_t dst_wlen = 0;
                int dst_immut = 0;
                if (llvmir_simd_is_ptrs_min_slots(dst_form, 4ULL, &df_s)
                    && OOP_IS_SMI(df_s[1]) && OOP_IS_SMI(df_s[2]) && OOP_IS_SMI(df_s[3])
                    && SMI_VAL(df_s[3]) == 32
                    && llvmir_simd_words32_u32(df_s[0], &dst_p, &dst_wlen, &dst_immut)
                    && !dst_immut) {
                    int64_t dw = SMI_VAL(df_s[1]);
                    int64_t dh = SMI_VAL(df_s[2]);
                    if (dw >= 0 && dh >= 0 && dw <= 0x20000000LL && dh <= 0x20000000LL
                        && dst_wlen >= dw * dh) {
                        int64_t destX = 0, destY = 0, width = 0, height = 0;
                        int64_t clipX = 0, clipY = 0, clipW = 0, clipH = 0;
                        if (llvmir_bb_coord_or_nil(bb_s[4],  nil_o, 0,  &destX)
                            && llvmir_bb_coord_or_nil(bb_s[5],  nil_o, 0,  &destY)
                            && llvmir_bb_coord_or_nil(bb_s[6],  nil_o, dw, &width)
                            && llvmir_bb_coord_or_nil(bb_s[7],  nil_o, dh, &height)
                            && llvmir_bb_coord_or_nil(bb_s[10], nil_o, 0,  &clipX)
                            && llvmir_bb_coord_or_nil(bb_s[11], nil_o, 0,  &clipY)
                            && llvmir_bb_coord_or_nil(bb_s[12], nil_o, dw, &clipW)
                            && llvmir_bb_coord_or_nil(bb_s[13], nil_o, dh, &clipH)) {
                            if (clipX < 0) { clipW += clipX; clipX = 0; }
                            if (clipY < 0) { clipH += clipY; clipY = 0; }
                            if (clipX + clipW > dw) { clipW = dw - clipX; }
                            if (clipY + clipH > dh) { clipH = dh - clipY; }

                            int no_source = (src_form == nil_o || rule == 0 || rule == 15);
                            if (no_source && (rule == 0 || rule == 15 || rule == 3)) {
                                uint32_t fill_word = (rule == 0) ? 0U : 0xFFFFFFFFU;
                                const uint32_t *half_p = NULL;
                                int64_t half_len = 0;
                                int ok_half = 1;
                                if (rule == 3 && half_form != nil_o) {
                                    uint32_t *hp = NULL;
                                    if (llvmir_simd_words32_u32(half_form, &hp, &half_len, NULL) && half_len > 0) {
                                        if (half_len == 1) {
                                            fill_word = hp[0];
                                        } else {
                                            half_p = hp;
                                        }
                                    } else {
                                        ok_half = 0;
                                    }
                                }
                                if (ok_half) {
                                    int64_t dx = (destX >= clipX) ? destX : clipX;
                                    int64_t bbW = (destX >= clipX) ? width : (width - (clipX - destX));
                                    if (dx + bbW > clipX + clipW) { bbW -= (dx + bbW) - (clipX + clipW); }
                                    int64_t dy = (destY >= clipY) ? destY : clipY;
                                    int64_t bbH = (destY >= clipY) ? height : (height - (clipY - destY));
                                    if (dy + bbH > clipY + clipH) { bbH -= (dy + bbH) - (clipY + clipH); }
                                    if (bbW > 0 && bbH > 0) {
                                        if (half_p == NULL) {
                                            llvmir_simd_bitblt_fill_u32(dst_p + dy * dw + dx, dw, fill_word, bbW, bbH);
                                        } else {
                                            for (int64_t r = 0; r < bbH; r++) {
                                                uint32_t hw = half_p[(dy + r) % half_len];
                                                llvmir_simd_bitblt_fill_u32(dst_p + (dy + r) * dw + dx, dw, hw, bbW, 1);
                                            }
                                        }
                                    }
                                    return;
                                }
                            } else if (!no_source && half_form == nil_o && cmap_o == nil_o
                                       && (rule == 3 || (rule == 34 && src_form != dst_form))) {
                                const Oop *sf_s = NULL;
                                uint32_t *src_p = NULL;
                                int64_t src_wlen = 0;
                                int64_t srcX = 0, srcY = 0;
                                if (llvmir_simd_is_ptrs_min_slots(src_form, 4ULL, &sf_s)
                                    && OOP_IS_SMI(sf_s[1]) && OOP_IS_SMI(sf_s[2]) && OOP_IS_SMI(sf_s[3])
                                    && SMI_VAL(sf_s[3]) == 32
                                    && llvmir_simd_words32_u32(sf_s[0], &src_p, &src_wlen, NULL)
                                    && (rule == 3 ? (src_form == dst_form || df_s[0] != sf_s[0]) : (df_s[0] != sf_s[0]))
                                    && llvmir_bb_coord_or_nil(bb_s[8], nil_o, 0, &srcX)
                                    && llvmir_bb_coord_or_nil(bb_s[9], nil_o, 0, &srcY)) {
                                    int64_t sw = SMI_VAL(sf_s[1]);
                                    int64_t sh = SMI_VAL(sf_s[2]);
                                    if (sw >= 0 && sh >= 0 && sw <= 0x20000000LL && sh <= 0x20000000LL
                                        && src_wlen >= sw * sh) {
                                        int64_t sx = (destX >= clipX) ? srcX : (srcX + (clipX - destX));
                                        int64_t dx = (destX >= clipX) ? destX : clipX;
                                        int64_t bbW = (destX >= clipX) ? width : (width - (clipX - destX));
                                        if (dx + bbW > clipX + clipW) { bbW -= (dx + bbW) - (clipX + clipW); }
                                        int64_t sy = (destY >= clipY) ? srcY : ((srcY + clipY) - destY);
                                        int64_t dy = (destY >= clipY) ? destY : clipY;
                                        int64_t bbH = (destY >= clipY) ? height : (height - (clipY - destY));
                                        if (dy + bbH > clipY + clipH) { bbH -= (dy + bbH) - (clipY + clipH); }
                                        if (sx < 0) { dx -= sx; bbW += sx; sx = 0; }
                                        if (sx + bbW > sw) { bbW -= (sx + bbW) - sw; }
                                        if (sy < 0) { dy -= sy; bbH += sy; sy = 0; }
                                        if (sy + bbH > sh) { bbH -= (sy + bbH) - sh; }
                                        if (bbW > 0 && bbH > 0) {
                                            if (rule == 3) {
                                                int32_t v_dir = 1;
                                                int32_t h_dir = 1;
                                                if (df_s[0] == sf_s[0] && dy >= sy) {
                                                    if (dy > sy) {
                                                        v_dir = -1;
                                                    } else if (dx > sx) {
                                                        h_dir = -1;
                                                    }
                                                }
                                                llvmir_simd_bitblt_copy_u32(
                                                    dst_p + dy * dw + dx, dw,
                                                    src_p + sy * sw + sx, sw,
                                                    bbW, bbH, v_dir, h_dir);
                                            } else {
                                                llvmir_simd_bitblt_blend34_u32(
                                                    dst_p + dy * dw + dx, dw,
                                                    src_p + sy * sw + sx, sw,
                                                    bbW, bbH);
                                            }
                                        }
                                        return;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    g_simd_orig_bitblt_copy_bits();
}

static inline int
llvmir_m23_load_matrix(Oop o, float **out_m, int *out_immut)
{
    uint32_t *wp = NULL;
    int64_t len = 0;
    if (!llvmir_simd_words32_u32(o, &wp, &len, out_immut) || len != 6) return 0;
    *out_m = (float *)wp;
    return 1;
}

static inline int
llvmir_m23_load_num(Oop o, double *out_v)
{
    if (OOP_IS_SMI(o)) {
        *out_v = (double)SMI_VAL(o);
        return 1;
    }
    return llvmir_simd_extract_double(o, out_v);
}

static inline int
llvmir_m23_load_point(Oop pt_o, uint32_t point_ci, double *out_x, double *out_y)
{
    if (pt_o == 0 || !OOP_IS_PTR(pt_o) || point_ci == 0U) return 0;
    uint32_t h = *(const uint32_t *)(uintptr_t)pt_o;
    if ((h & SPUR_CLASS_INDEX_MASK) != point_ci) return 0;
    const Oop *s = (const Oop *)((const char *)(uintptr_t)pt_o + SPUR_BASE_HEADER_SIZE);
    return llvmir_m23_load_num(s[0], out_x) && llvmir_m23_load_num(s[1], out_y);
}

static inline int
llvmir_m23_okay_int(double v)
{
    return (v >= (double)MinSmallInteger) && (v < (double)MaxSmallInteger);
}

static inline Oop
llvmir_m23_alloc_eden_point(uint64_t phdr, int64_t x, int64_t y)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    usqInt fs = (usqInt)GIV(freeStart);
    if (__builtin_expect(fs + 24ULL > (usqInt)GIV(scavengeThreshold), 0)) {
        return 0;
    }
    GIV(freeStart) = (sqInt)(fs + 24ULL);
    uint64_t *p = (uint64_t *)(uintptr_t)fs;
    p[0] = phdr;
    p[1] = ((uint64_t)x << 3) | 1ULL;
    p[2] = ((uint64_t)y << 3) | 1ULL;
    return (Oop)fs;
}

static void
llvmir_simd_prim_m23_transform_point(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop pt_o = *(const Oop *)sp;
        Oop m_o  = *(const Oop *)(sp + 8);
        uint64_t phdr = llvmir_cached_point_header();
        uint32_t pci  = (uint32_t)phdr & SPUR_CLASS_INDEX_MASK;
        float *m = NULL;
        double ax = 0.0, ay = 0.0;
        if (phdr != 0ULL
            && llvmir_m23_load_matrix(m_o, &m, NULL)
            && llvmir_m23_load_point(pt_o, pci, &ax, &ay)) {
            double xy[2];
            llvmir_simd_m23_transform_point(xy, m, ax, ay);
            double rx = __builtin_round(xy[0]);
            double ry = __builtin_round(xy[1]);
            if (llvmir_m23_okay_int(rx) && llvmir_m23_okay_int(ry)) {
                Oop res = llvmir_m23_alloc_eden_point(phdr, (int64_t)rx, (int64_t)ry);
                if (res != 0) {
                    char *nsp = sp + 8;
                    *(Oop *)nsp = res;
                    GIV(stackPointer) = nsp;
                    return;
                }
            }
        }
    }
    if (g_simd_orig_m23_transform_point != NULL) {
        g_simd_orig_m23_transform_point();
        return;
    }
    GIV(primFailCode) = PrimErrGenericFailure;
}

static void
llvmir_simd_prim_m23_transform_rect(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 2) {
        char *sp  = GIV(stackPointer);
        Oop dst_o = *(const Oop *)sp;
        Oop src_o = *(const Oop *)(sp + 8);
        Oop m_o   = *(const Oop *)(sp + 16);
        uint64_t phdr = llvmir_cached_point_header();
        uint32_t pci  = (uint32_t)phdr & SPUR_CLASS_INDEX_MASK;
        float *m = NULL;
        const Oop *src_s = NULL, *dst_s = NULL;
        if (phdr != 0ULL
            && llvmir_m23_load_matrix(m_o, &m, NULL)
            && llvmir_simd_is_ptrs_min_slots(src_o, 2ULL, &src_s)
            && llvmir_simd_is_ptrs_min_slots(dst_o, 2ULL, &dst_s)) {
            uint32_t sh = *(const uint32_t *)(uintptr_t)src_o;
            uint32_t dh = *(const uint32_t *)(uintptr_t)dst_o;
            uint8_t sns = *(const uint8_t *)((const char *)(uintptr_t)src_o + 7U);
            uint8_t dns = *(const uint8_t *)((const char *)(uintptr_t)dst_o + 7U);
            if (sns == 2U && dns == 2U
                && (sh & SPUR_CLASS_INDEX_MASK) == (dh & SPUR_CLASS_INDEX_MASK)) {
                if ((dh & SPUR_IMMUTABLE_BIT) != 0U) {
                    if (g_simd_orig_m23_transform_rect != NULL) {
                        g_simd_orig_m23_transform_rect();
                    } else {
                        GIV(primFailCode) = PrimErrNoModification;
                    }
                    return;
                }
                if ((usqInt)GIV(freeStart) + 48ULL <= (usqInt)GIV(scavengeThreshold)) {
                    double ox = 0.0, oy = 0.0, cx = 0.0, cy = 0.0;
                    if (llvmir_m23_load_point(src_s[0], pci, &ox, &oy)
                        && llvmir_m23_load_point(src_s[1], pci, &cx, &cy)) {
                        double mm[4];
                        llvmir_simd_m23_transform_rect(mm, m, ox, oy, cx, cy);
                        double r0 = __builtin_round(mm[0]);
                        double r1 = __builtin_round(mm[1]);
                        double r2 = __builtin_round(mm[2]);
                        double r3 = __builtin_round(mm[3]);
                        if (llvmir_m23_okay_int(r0) && llvmir_m23_okay_int(r1)
                            && llvmir_m23_okay_int(r2) && llvmir_m23_okay_int(r3)) {
                            Oop p_orig = llvmir_m23_alloc_eden_point(phdr, (int64_t)r0, (int64_t)r1);
                            Oop p_corn = llvmir_m23_alloc_eden_point(phdr, (int64_t)r2, (int64_t)r3);
                            storePointerofObjectwithValue(0, (sqInt)dst_o, (sqInt)p_orig);
                            storePointerofObjectwithValue(1, (sqInt)dst_o, (sqInt)p_corn);
                            char *nsp = sp + 16;
                            *(Oop *)nsp = dst_o;
                            GIV(stackPointer) = nsp;
                            return;
                        }
                    }
                }
            }
        }
    }
    if (g_simd_orig_m23_transform_rect != NULL) {
        g_simd_orig_m23_transform_rect();
        return;
    }
    GIV(primFailCode) = PrimErrGenericFailure;
}

static void
llvmir_simd_prim_m23_compose(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 2) {
        char *sp = GIV(stackPointer);
        Oop m3_o = *(const Oop *)sp;
        Oop m2_o = *(const Oop *)(sp + 8);
        Oop m1_o = *(const Oop *)(sp + 16);
        float *m1 = NULL, *m2 = NULL, *m3 = NULL;
        int m3_immut = 0;
        if (llvmir_m23_load_matrix(m3_o, &m3, &m3_immut)
            && llvmir_m23_load_matrix(m2_o, &m2, NULL)
            && llvmir_m23_load_matrix(m1_o, &m1, NULL)) {
            if (m3_immut) {
                if (g_simd_orig_m23_compose != NULL) {
                    g_simd_orig_m23_compose();
                } else {
                    GIV(primFailCode) = PrimErrNoModification;
                }
                return;
            }
            llvmir_simd_m23_compose(m3, m1, m2);
            char *nsp = sp + 16;
            *(Oop *)nsp = m3_o;
            GIV(stackPointer) = nsp;
            return;
        }
    }
    if (g_simd_orig_m23_compose != NULL) {
        g_simd_orig_m23_compose();
        return;
    }
    GIV(primFailCode) = PrimErrGenericFailure;
}

static void
llvmir_simd_prim_m23_is_identity(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 0) {
        char *sp = GIV(stackPointer);
        float *m = NULL;
        if (llvmir_m23_load_matrix(*(const Oop *)sp, &m, NULL)) {
            int ok = (m[0] == 1.0f) && (m[1] == 0.0f) && (m[2] == 0.0f)
                  && (m[3] == 0.0f) && (m[4] == 1.0f) && (m[5] == 0.0f);
            *(Oop *)sp = ok ? (Oop)GIV(trueObj) : (Oop)GIV(falseObj);
            return;
        }
    }
    if (g_simd_orig_m23_is_identity != NULL) {
        g_simd_orig_m23_is_identity();
        return;
    }
    GIV(primFailCode) = PrimErrGenericFailure;
}

static void
llvmir_simd_prim_m23_is_pure_trans(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 0) {
        char *sp = GIV(stackPointer);
        float *m = NULL;
        if (llvmir_m23_load_matrix(*(const Oop *)sp, &m, NULL)) {
            int ok = (m[0] == 1.0f) && (m[1] == 0.0f) && (m[3] == 0.0f) && (m[4] == 1.0f);
            *(Oop *)sp = ok ? (Oop)GIV(trueObj) : (Oop)GIV(falseObj);
            return;
        }
    }
    if (g_simd_orig_m23_is_pure_trans != NULL) {
        g_simd_orig_m23_is_pure_trans();
        return;
    }
    GIV(primFailCode) = PrimErrGenericFailure;
}

/* LargeIntegers Stage 3 helpers */
#define LLVMIR_LI_STACK_DIGITS 128

static inline int
llvmir_li_extract(Oop o, uint32_t small_buf[2], const uint32_t **out_digits,
                  int64_t *out_byte_len, int64_t *out_digit_len, int *out_neg)
{
    if (OOP_IS_SMI(o)) {
        int64_t v = SMI_VAL(o);
        uint64_t mag = (v < 0) ? (0ULL - (uint64_t)v) : (uint64_t)v;
        small_buf[0] = (uint32_t)(mag & 0xFFFFFFFFULL);
        small_buf[1] = (uint32_t)(mag >> 32);
        int64_t blen = (mag == 0ULL) ? 1 : (int64_t)((64 - __builtin_clzll(mag) + 7) >> 3);
        *out_digits    = small_buf;
        *out_byte_len  = blen;
        *out_digit_len = (blen + 3) >> 2;
        *out_neg       = (v < 0) ? 1 : 0;
        return 1;
    }
    if (o == 0 || !OOP_IS_PTR(o)) return 0;
    uint32_t h = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci != ClassLargePositiveIntegerCompactIndex && ci != ClassLargeNegativeIntegerCompactIndex) {
        return 0;
    }
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_BYTE || fmt >= SPUR_FMT_FIRST_METHOD) return 0;
    uint64_t ns = (uint64_t)*(const uint8_t *)((const char *)(uintptr_t)o + 7U);
    if (ns == 255ULL) {
        ns = (*(const uint64_t *)((const char *)(uintptr_t)o - 8U)) & 0x00FFFFFFFFFFFFFFULL;
    }
    int64_t blen = (int64_t)((ns << 3) - (uint64_t)(fmt & 7U));
    if (blen <= 0) return 0;
    *out_digits    = (const uint32_t *)((const char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    *out_byte_len  = blen;
    *out_digit_len = (blen + 3) >> 2;
    *out_neg       = (ci == ClassLargeNegativeIntegerCompactIndex) ? 1 : 0;
    return 1;
}

static inline Oop
llvmir_li_alloc_bytes(int neg, int64_t byte_len)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t ci = neg ? ClassLargeNegativeIntegerCompactIndex : ClassLargePositiveIntegerCompactIndex;
    if (byte_len >= 1 && byte_len <= 2032) {
        uint64_t ns = (uint64_t)(byte_len + 7) >> 3;
        usqInt num_bytes = (usqInt)(8ULL + (ns << 3));
        usqInt fs = (usqInt)GIV(freeStart);
        if (__builtin_expect(fs + num_bytes <= (usqInt)GIV(scavengeThreshold), 1)) {
            GIV(freeStart) = (sqInt)(fs + num_bytes);
            uint32_t fmt = SPUR_FMT_FIRST_BYTE + (uint32_t)(((uint64_t)(ns << 3) - (uint64_t)byte_len) & 7ULL);
            *(uint64_t *)(uintptr_t)fs = (ns << SPUR_NUM_SLOTS_SHIFT)
                                       | ((uint64_t)fmt << SPUR_FORMAT_SHIFT)
                                       | (uint64_t)ci;
            *(uint64_t *)((char *)(uintptr_t)fs + 8U + ((size_t)(ns - 1ULL) << 3)) = 0ULL;
            return (Oop)fs;
        }
    }
    sqInt cls = (sqInt)unsignedLongAt((GIV(classTableFirstPage) + BaseHeaderSize) + ((sqInt)ci << 3));
    return (Oop)instantiateClassindexableSize(cls, (sqInt)byte_len);
}

static inline Oop
llvmir_li_normalize_digits(const uint32_t *digits, int64_t dlen, int neg)
{
    while (dlen > 0 && digits[dlen - 1] == 0U) {
        dlen--;
    }
    if (dlen == 0) {
        return (Oop)1ULL; /* SmallInteger 0 */
    }
    uint32_t top = digits[dlen - 1];
    if (dlen <= 2) {
        uint64_t mag = (dlen == 2)
            ? (((uint64_t)top << 32) | (uint64_t)digits[0])
            : (uint64_t)top;
        if (neg) {
            uint64_t min_mag = 0ULL - (uint64_t)MinSmallInteger;
            if (mag <= min_mag) {
                int64_t sv = (int64_t)(0ULL - mag);
                return (Oop)(((uint64_t)sv << 3) | 1ULL);
            }
        } else {
            if (mag <= (uint64_t)MaxSmallInteger) {
                return (Oop)((mag << 3) | 1ULL);
            }
        }
    }
    int64_t byte_len = dlen * 4;
    uint32_t v = top;
    if (v <= 0xFFFFU) {
        byte_len -= 2;
    } else {
        v >>= 16;
    }
    if (v <= 0xFFU) {
        byte_len -= 1;
    }
    Oop res = llvmir_li_alloc_bytes(neg, byte_len);
    if (!res) return 0;
    memcpy((char *)(uintptr_t)res + SPUR_BASE_HEADER_SIZE, digits, (size_t)dlen * sizeof(uint32_t));
    return res;
}

static void
llvmir_simd_prim_li_cmp(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop second_o = *(const Oop *)sp;
        Oop first_o  = *(const Oop *)(sp + 8);
        uint32_t s1[2], s2[2];
        const uint32_t *p1 = NULL, *p2 = NULL;
        int64_t b1 = 0, b2 = 0, d1 = 0, d2 = 0;
        int n1 = 0, n2 = 0;
        if (llvmir_li_extract(first_o, s1, &p1, &b1, &d1, &n1)
            && llvmir_li_extract(second_o, s2, &p2, &b2, &d2, &n2)) {
            int64_t cmp;
            if (OOP_IS_SMI(first_o)) {
                if (OOP_IS_SMI(second_o)) {
                    uint64_t m1 = ((uint64_t)s1[1] << 32) | (uint64_t)s1[0];
                    uint64_t m2 = ((uint64_t)s2[1] << 32) | (uint64_t)s2[0];
                    cmp = (m1 == m2) ? 0 : ((m1 < m2) ? -1 : 1);
                } else {
                    cmp = -1;
                }
            } else if (OOP_IS_SMI(second_o)) {
                cmp = 1;
            } else if (d1 != d2) {
                cmp = (d2 > d1) ? -1 : 1;
            } else {
                cmp = (int64_t)llvmir_simd_li_cmp_u32(p1, p2, d1);
            }
            char *nsp = sp + 8;
            *(Oop *)nsp = (Oop)(((uint64_t)cmp << 3) | 1ULL);
            GIV(stackPointer) = nsp;
            return;
        }
    }
    g_simd_orig_li_cmp();
}

static void
llvmir_simd_prim_li_add(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop second_o = *(const Oop *)sp;
        Oop first_o  = *(const Oop *)(sp + 8);
        uint32_t s1[2], s2[2];
        const uint32_t *p1 = NULL, *p2 = NULL;
        int64_t b1 = 0, b2 = 0, d1 = 0, d2 = 0;
        int n1 = 0, n2 = 0;
        if (llvmir_li_extract(first_o, s1, &p1, &b1, &d1, &n1)
            && llvmir_li_extract(second_o, s2, &p2, &b2, &d2, &n2)) {
            int64_t long_dlen  = (d1 < d2) ? d2 : d1;
            int64_t short_dlen = (d1 <= d2) ? d1 : d2;
            const uint32_t *p_short = (d1 <= d2) ? p1 : p2;
            const uint32_t *p_long  = (d1 <= d2) ? p2 : p1;
            if (long_dlen <= LLVMIR_LI_STACK_DIGITS) {
                uint32_t sum_buf[LLVMIR_LI_STACK_DIGITS];
                uint32_t over = llvmir_simd_li_add_u32(sum_buf, p_short, short_dlen, p_long, long_dlen);
                Oop res;
                if (over == 0U) {
                    res = llvmir_li_normalize_digits(sum_buf, long_dlen, n1);
                } else {
                    res = llvmir_li_alloc_bytes(n1, (long_dlen * 4) + 1);
                    if (res) {
                        uint32_t *dst = (uint32_t *)((char *)(uintptr_t)res + SPUR_BASE_HEADER_SIZE);
                        memcpy(dst, sum_buf, (size_t)long_dlen * sizeof(uint32_t));
                        dst[long_dlen] = over;
                    }
                }
                if (res != 0) {
                    char *nsp = sp + 8;
                    *(Oop *)nsp = res;
                    GIV(stackPointer) = nsp;
                    return;
                }
            }
        }
    }
    g_simd_orig_li_add();
}

static void
llvmir_simd_prim_li_sub(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop second_o = *(const Oop *)sp;
        Oop first_o  = *(const Oop *)(sp + 8);
        uint32_t s1[2], s2[2];
        const uint32_t *p1 = NULL, *p2 = NULL;
        int64_t b1 = 0, b2 = 0, d1 = 0, d2 = 0;
        int n1 = 0, n2 = 0;
        if (llvmir_li_extract(first_o, s1, &p1, &b1, &d1, &n1)
            && llvmir_li_extract(second_o, s2, &p2, &b2, &d2, &n2)) {
            if (d1 == d2) {
                while (d1 > 1 && p1[d1 - 1] == p2[d1 - 1]) {
                    d1--;
                }
                d2 = d1;
            }
            int first_smaller = (d1 < d2) || (d1 == d2 && d1 > 0 && p1[d1 - 1] < p2[d1 - 1]);
            int64_t large_dlen = first_smaller ? d2 : d1;
            int64_t small_dlen = first_smaller ? d1 : d2;
            int neg = first_smaller ? (n1 == 0) : n1;
            if (large_dlen <= LLVMIR_LI_STACK_DIGITS) {
                uint32_t res_buf[LLVMIR_LI_STACK_DIGITS];
                if (first_smaller) {
                    llvmir_simd_li_sub_u32(res_buf, p1, small_dlen, p2, large_dlen);
                } else {
                    llvmir_simd_li_sub_u32(res_buf, p2, small_dlen, p1, large_dlen);
                }
                Oop res = llvmir_li_normalize_digits(res_buf, large_dlen, neg);
                if (res != 0) {
                    char *nsp = sp + 8;
                    *(Oop *)nsp = res;
                    GIV(stackPointer) = nsp;
                    return;
                }
            }
        }
    }
    g_simd_orig_li_sub();
}

static void
llvmir_simd_prim_li_mul_neg(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 2) {
        char *sp = GIV(stackPointer);
        Oop neg_o    = *(const Oop *)sp;
        Oop second_o = *(const Oop *)(sp + 8);
        Oop first_o  = *(const Oop *)(sp + 16);
        int neg = -1;
        if (neg_o == (Oop)GIV(trueObj)) neg = 1;
        else if (neg_o == (Oop)GIV(falseObj)) neg = 0;
        if (neg >= 0) {
            uint32_t s1[2], s2[2];
            const uint32_t *p1 = NULL, *p2 = NULL;
            int64_t b1 = 0, b2 = 0, d1 = 0, d2 = 0;
            int n1 = 0, n2 = 0;
            if (llvmir_li_extract(first_o, s1, &p1, &b1, &d1, &n1)
                && llvmir_li_extract(second_o, s2, &p2, &b2, &d2, &n2)) {
                int64_t short_blen = (b1 <= b2) ? b1 : b2;
                int64_t long_blen  = (b1 <= b2) ? b2 : b1;
                const uint32_t *p_short = (b1 <= b2) ? p1 : p2;
                const uint32_t *p_long  = (b1 <= b2) ? p2 : p1;
                int64_t short_dlen = (short_blen + 3) >> 2;
                int64_t long_dlen  = (long_blen + 3) >> 2;
                int64_t res_dlen   = (b1 + b2 + 3) >> 2;
                /* Delegate operands above Karatsuba threshold (48 32-bit limbs = 24 64-bit limbs)
                 * or stack buffer limit to LargeIntegersKernels.c! */
                if (short_dlen < 48 && (short_dlen + long_dlen) <= LLVMIR_LI_STACK_DIGITS) {
                    uint32_t prod_buf[LLVMIR_LI_STACK_DIGITS + 2];
                    llvmir_simd_li_mul_u32(prod_buf, p_short, short_dlen, p_long, long_dlen);
                    Oop res = llvmir_li_normalize_digits(prod_buf, res_dlen, neg);
                    if (res != 0) {
                        char *nsp = sp + 16;
                        *(Oop *)nsp = res;
                        GIV(stackPointer) = nsp;
                        return;
                    }
                }
            }
        }
    }
    g_simd_orig_li_mul_neg();
}

static void
llvmir_simd_prim_li_bitop(int op_kind, void (*orig_fn)(void))
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) == 1) {
        char *sp = GIV(stackPointer);
        Oop second_o = *(const Oop *)sp;
        Oop first_o  = *(const Oop *)(sp + 8);
        uint32_t s1[2], s2[2];
        const uint32_t *p1 = NULL, *p2 = NULL;
        int64_t b1 = 0, b2 = 0, d1 = 0, d2 = 0;
        int n1 = 0, n2 = 0;
        if (llvmir_li_extract(first_o, s1, &p1, &b1, &d1, &n1) && !n1
            && llvmir_li_extract(second_o, s2, &p2, &b2, &d2, &n2) && !n2) {
            const uint32_t *p_short = (b1 < b2) ? p1 : p2;
            const uint32_t *p_long  = (b1 < b2) ? p2 : p1;
            int64_t short_dlen = (((b1 < b2) ? b1 : b2) + 3) >> 2;
            int64_t long_dlen  = (((b1 < b2) ? b2 : b1) + 3) >> 2;
            int64_t out_dlen = (op_kind == 0) ? short_dlen : long_dlen;
            if (out_dlen <= LLVMIR_LI_STACK_DIGITS) {
                uint32_t res_buf[LLVMIR_LI_STACK_DIGITS];
                if (op_kind == 0) {
                    llvmir_simd_li_bitand_u32(res_buf, p_short, short_dlen, p_long);
                } else if (op_kind == 1) {
                    llvmir_simd_li_bitor_u32(res_buf, p_short, short_dlen, p_long, long_dlen);
                } else {
                    llvmir_simd_li_bitxor_u32(res_buf, p_short, short_dlen, p_long, long_dlen);
                }
                Oop res = llvmir_li_normalize_digits(res_buf, out_dlen, 0);
                if (res != 0) {
                    char *nsp = sp + 8;
                    *(Oop *)nsp = res;
                    GIV(stackPointer) = nsp;
                    return;
                }
            }
        }
    }
    orig_fn();
}

static void llvmir_simd_prim_li_bitand(void) { llvmir_simd_prim_li_bitop(0, g_simd_orig_li_bitand); }
static void llvmir_simd_prim_li_bitor(void)  { llvmir_simd_prim_li_bitop(1, g_simd_orig_li_bitor); }
static void llvmir_simd_prim_li_bitxor(void) { llvmir_simd_prim_li_bitop(2, g_simd_orig_li_bitxor); }

/* =========================================================================
 * Built-In Module 'SimdBulkVM' Named Primitives (Native + WebAssembly)
 *   - Unsigned 32-bit bulk ops on WordArray / Bitmap (fmt 10..11)
 *   - Signed 32-bit bulk ops on IntegerArray (fmt 10..11)
 *   - IEEE-754 64-bit bulk ops on Float64Array (fmt 9)
 * ========================================================================= */
static uint32_t g_simdbulk_word_ci = 0U;
static uint64_t g_simdbulk_word_ep = 0ULL;
static uint32_t g_simdbulk_bmap_ci = 0U;
static uint64_t g_simdbulk_bmap_ep = 0ULL;
static uint32_t g_simdbulk_i32_ci  = 0U;
static uint64_t g_simdbulk_i32_ep  = 0ULL;

static inline int
llvmir_simdbulk_u32_buf(Oop *io_oop, uint32_t **out_ptr, int64_t *out_len, int *out_immut)
{
    Oop o = llvmir_matrix_follow_fwd(*io_oop);
    *io_oop = o;
    float *fp = llvmir_prim_words32_data(o, out_len);
    if (!fp) return 0;
    uint32_t h  = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    int ok = ((ci == g_simdbulk_word_ci && g_simdbulk_word_ep == g_become_epoch)
           || (ci == g_simdbulk_bmap_ci && g_simdbulk_bmap_ep == g_become_epoch));
    if (__builtin_expect(!ok, 0)) {
        if (!llvmir_matrix_verify_float_array_ci(ci, -1, 10U, 11U, "WordArray", 9U,
                                                 &g_simdbulk_word_ci, &g_simdbulk_word_ep)
            && !llvmir_matrix_verify_float_array_ci(ci, -1, 10U, 11U, "Bitmap", 6U,
                                                    &g_simdbulk_bmap_ci, &g_simdbulk_bmap_ep)) {
            return 0;
        }
    }
    *out_ptr = (uint32_t *)fp;
    if (out_immut) *out_immut = ((h & SPUR_IMMUTABLE_BIT) != 0U) ? 1 : 0;
    return 1;
}

static inline int
llvmir_simdbulk_i32_buf(Oop *io_oop, int32_t **out_ptr, int64_t *out_len, int *out_immut)
{
    Oop o = llvmir_matrix_follow_fwd(*io_oop);
    *io_oop = o;
    float *fp = llvmir_prim_words32_data(o, out_len);
    if (!fp) return 0;
    uint32_t h  = *(const uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (__builtin_expect(ci != g_simdbulk_i32_ci || g_simdbulk_i32_ep != g_become_epoch, 0)) {
        if (!llvmir_matrix_verify_float_array_ci(ci, -1, 10U, 11U, "IntegerArray", 12U,
                                                 &g_simdbulk_i32_ci, &g_simdbulk_i32_ep)) {
            return 0;
        }
    }
    *out_ptr = (int32_t *)fp;
    if (out_immut) *out_immut = ((h & SPUR_IMMUTABLE_BIT) != 0U) ? 1 : 0;
    return 1;
}

static inline Oop
llvmir_simdbulk_box_i64(int64_t v)
{
    if (v >= MinSmallInteger && v <= MaxSmallInteger) {
        return (Oop)(((uint64_t)v << 3) | 1ULL);
    }
    return (Oop)signed64BitIntegerFor((sqLong)v);
}

static inline Oop
llvmir_simdbulk_box_u64(uint64_t v)
{
    if (v <= (uint64_t)MaxSmallInteger) {
        return (Oop)((v << 3) | 1ULL);
    }
    return (Oop)positive64BitIntegerFor((usqLong)v);
}

static void
llvmir_simdbulk_prim_u32_sum(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    uint32_t *p = NULL;
    int64_t len = 0;
    if (!llvmir_simdbulk_u32_buf(&a_o, &p, &len, NULL)) { GIV(primFailCode) = PrimErrBadArgument; return; }
    uint64_t res = (uint64_t)llvmir_simd_u32_sum(p, len);
    Oop boxed = llvmir_simdbulk_box_u64(res);
    if (__builtin_expect(!boxed, 0)) { GIV(primFailCode) = PrimErrNoMemory; return; }
    char *nsp = GIV(stackPointer) + (size_t)ac * 8U;
    *(Oop *)nsp = boxed;
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_u32_minmax(int is_max)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    uint32_t *p = NULL;
    int64_t len = 0;
    if (!llvmir_simdbulk_u32_buf(&a_o, &p, &len, NULL) || len <= 0) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    uint32_t res = is_max ? llvmir_simd_u32_max(p, len) : llvmir_simd_u32_min(p, len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = (Oop)(((uint64_t)res << 3) | 1ULL);
    GIV(stackPointer) = nsp;
}

static void llvmir_simdbulk_prim_u32_min(void) { llvmir_simdbulk_prim_u32_minmax(0); }
static void llvmir_simdbulk_prim_u32_max(void) { llvmir_simdbulk_prim_u32_minmax(1); }

static void
llvmir_simdbulk_prim_u32_axpy(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 3 && ac != 2) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop alpha_o = llvmir_matrix_follow_fwd(*(const Oop *)sp);
    Oop x_o     = *(const Oop *)(sp + 8U);
    Oop y_o     = *(const Oop *)(sp + 16U);
    uint32_t *y_p = NULL, *x_p = NULL;
    int64_t y_len = 0, x_len = 0;
    int y_immut = 0;
    if (!OOP_IS_SMI(alpha_o)
        || !llvmir_simdbulk_u32_buf(&y_o, &y_p, &y_len, &y_immut)
        || !llvmir_simdbulk_u32_buf(&x_o, &x_p, &x_len, NULL)
        || x_len < y_len) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    int64_t alpha_v = SMI_VAL(alpha_o);
    if (alpha_v < 0 || alpha_v > 0xFFFFFFFFLL) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (y_immut) { GIV(primFailCode) = PrimErrNoModification; return; }
    llvmir_simd_u32_axpy(y_p, x_p, (uint32_t)alpha_v, y_len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = y_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_u32_bitop(void (*kernel)(uint32_t *, const uint32_t *, int64_t))
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 2 && ac != 1) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop src_o = *(const Oop *)sp;
    Oop dst_o = *(const Oop *)(sp + 8U);
    uint32_t *dst_p = NULL, *src_p = NULL;
    int64_t dst_len = 0, src_len = 0;
    int dst_immut = 0;
    if (!llvmir_simdbulk_u32_buf(&dst_o, &dst_p, &dst_len, &dst_immut)
        || !llvmir_simdbulk_u32_buf(&src_o, &src_p, &src_len, NULL)
        || src_len < dst_len) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (dst_immut) { GIV(primFailCode) = PrimErrNoModification; return; }
    kernel(dst_p, src_p, dst_len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = dst_o;
    GIV(stackPointer) = nsp;
}

static void llvmir_simdbulk_prim_u32_bitand(void) { llvmir_simdbulk_prim_u32_bitop(llvmir_simd_u32_bitand); }
static void llvmir_simdbulk_prim_u32_bitor(void)  { llvmir_simdbulk_prim_u32_bitop(llvmir_simd_u32_bitor); }
static void llvmir_simdbulk_prim_u32_bitxor(void) { llvmir_simdbulk_prim_u32_bitop(llvmir_simd_u32_bitxor); }

static void
llvmir_simdbulk_prim_u32_ctpop(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    uint32_t *p = NULL;
    int64_t len = 0;
    if (!llvmir_simdbulk_u32_buf(&a_o, &p, &len, NULL)) { GIV(primFailCode) = PrimErrBadArgument; return; }
    int64_t res = llvmir_simd_u32_ctpop(p, len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = (Oop)(((uint64_t)res << 3) | 1ULL);
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_u32_hash(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    uint32_t *p = NULL;
    int64_t len = 0;
    if (!llvmir_simdbulk_u32_buf(&a_o, &p, &len, NULL)) { GIV(primFailCode) = PrimErrBadArgument; return; }
    uint32_t h = llvmir_simd_u32_hash(p, len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = (Oop)(((uint64_t)h << 3) | 1ULL);
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_i32_sum(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    int32_t *p = NULL;
    int64_t len = 0;
    if (!llvmir_simdbulk_i32_buf(&a_o, &p, &len, NULL)) { GIV(primFailCode) = PrimErrBadArgument; return; }
    int64_t res = llvmir_simd_i32_sum(p, len);
    Oop boxed = llvmir_simdbulk_box_i64(res);
    if (__builtin_expect(!boxed, 0)) { GIV(primFailCode) = PrimErrNoMemory; return; }
    char *nsp = GIV(stackPointer) + (size_t)ac * 8U;
    *(Oop *)nsp = boxed;
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_i32_minmax(int is_max)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    int32_t *p = NULL;
    int64_t len = 0;
    if (!llvmir_simdbulk_i32_buf(&a_o, &p, &len, NULL) || len <= 0) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    int32_t res = is_max ? llvmir_simd_i32_max(p, len) : llvmir_simd_i32_min(p, len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = (Oop)(((uint64_t)(int64_t)res << 3) | 1ULL);
    GIV(stackPointer) = nsp;
}

static void llvmir_simdbulk_prim_i32_min(void) { llvmir_simdbulk_prim_i32_minmax(0); }
static void llvmir_simdbulk_prim_i32_max(void) { llvmir_simdbulk_prim_i32_minmax(1); }

static void
llvmir_simdbulk_prim_i32_axpy(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 3 && ac != 2) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop alpha_o = llvmir_matrix_follow_fwd(*(const Oop *)sp);
    Oop x_o     = *(const Oop *)(sp + 8U);
    Oop y_o     = *(const Oop *)(sp + 16U);
    int32_t *y_p = NULL, *x_p = NULL;
    int64_t y_len = 0, x_len = 0;
    int y_immut = 0;
    if (!OOP_IS_SMI(alpha_o)
        || !llvmir_simdbulk_i32_buf(&y_o, &y_p, &y_len, &y_immut)
        || !llvmir_simdbulk_i32_buf(&x_o, &x_p, &x_len, NULL)
        || x_len < y_len) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    int64_t alpha_v = SMI_VAL(alpha_o);
    if (alpha_v < -2147483648LL || alpha_v > 2147483647LL) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (y_immut) { GIV(primFailCode) = PrimErrNoModification; return; }
    llvmir_simd_i32_axpy(y_p, x_p, (int32_t)alpha_v, y_len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = y_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_f64_sum(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    double *p = NULL;
    int64_t len = 0;
    if (!llvmir_matrix_f64_buf(&a_o, &p, &len, NULL)) { GIV(primFailCode) = PrimErrBadArgument; return; }
    double res = llvmir_simd_f64_sum(p, len);
    Oop boxed = (Oop)floatObjectOf(res);
    if (__builtin_expect(!boxed, 0)) { GIV(primFailCode) = PrimErrNoMemory; return; }
    char *nsp = GIV(stackPointer) + (size_t)ac * 8U;
    *(Oop *)nsp = boxed;
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_f64_minmax(int is_max)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    double *p = NULL;
    int64_t len = 0;
    if (!llvmir_matrix_f64_buf(&a_o, &p, &len, NULL) || len <= 0) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    double res = is_max ? llvmir_simd_f64_max(p, len) : llvmir_simd_f64_min(p, len);
    Oop boxed = (Oop)floatObjectOf(res);
    if (__builtin_expect(!boxed, 0)) { GIV(primFailCode) = PrimErrNoMemory; return; }
    char *nsp = GIV(stackPointer) + (size_t)ac * 8U;
    *(Oop *)nsp = boxed;
    GIV(stackPointer) = nsp;
}

static void llvmir_simdbulk_prim_f64_min(void) { llvmir_simdbulk_prim_f64_minmax(0); }
static void llvmir_simdbulk_prim_f64_max(void) { llvmir_simdbulk_prim_f64_minmax(1); }

static void
llvmir_simdbulk_prim_f64_axpy(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 3 && ac != 2) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop alpha_o = *(const Oop *)sp;
    Oop x_o     = *(const Oop *)(sp + 8U);
    Oop y_o     = *(const Oop *)(sp + 16U);
    double *y_p = NULL, *x_p = NULL;
    int64_t y_len = 0, x_len = 0;
    double alpha_d = 0.0;
    int y_immut = 0;
    if (!llvmir_matrix_extract_double(alpha_o, &alpha_d)
        || !llvmir_matrix_f64_buf(&y_o, &y_p, &y_len, &y_immut)
        || !llvmir_matrix_f64_buf(&x_o, &x_p, &x_len, NULL)
        || x_len < y_len) {
        GIV(primFailCode) = PrimErrBadArgument;
        return;
    }
    if (y_immut) { GIV(primFailCode) = PrimErrNoModification; return; }
    llvmir_simd_f64_axpy(y_p, x_p, alpha_d, y_len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = y_o;
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_f64_hash(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    sqInt ac = GIV(argumentCount);
    if (ac != 1 && ac != 0) { GIV(primFailCode) = PrimErrBadNumArgs; return; }
    char *sp = GIV(stackPointer);
    Oop a_o = *(const Oop *)sp;
    double *p = NULL;
    int64_t len = 0;
    if (!llvmir_matrix_f64_buf(&a_o, &p, &len, NULL)) { GIV(primFailCode) = PrimErrBadArgument; return; }
    uint32_t h = llvmir_simd_f64_hash((const uint32_t *)p, len);
    char *nsp = sp + (size_t)ac * 8U;
    *(Oop *)nsp = (Oop)(((uint64_t)h << 3) | 1ULL);
    GIV(stackPointer) = nsp;
}

static void
llvmir_simdbulk_prim_info(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 0) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    sqInt arr = instantiateClassindexableSize(splObj(ClassArray), 3);
    if (!arr) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    pushRemappableOop(arr);
    sqInt mod_str = instantiateClassindexableSize(splObj(ClassByteString), 10);
    arr = popRemappableOop();
    if (!mod_str) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    memcpy((char *)(uintptr_t)mod_str + SPUR_BASE_HEADER_SIZE, "SimdBulkVM", 10U);
    storePointerofObjectwithValue(0, arr, (sqInt)(((uint64_t)1ULL << 3) | 1ULL));
    storePointerofObjectwithValue(1, arr, mod_str);
    storePointerofObjectwithValue(2, arr, GIV(trueObj));
    *(Oop *)GIV(stackPointer) = (Oop)arr;
}

#include "generic_dispatch.inc"

static void (*llvmir_simd_resolve_named_prim(const char *mod_p, int64_t mod_len,
                                             const char *fn_p, int64_t fn_len,
                                             void (*orig)(void)))(void)
{
    if (mod_len == 17 && memcmp(mod_p, "GenericDispatchVM", 17) == 0) {
        if (fn_len == 22 && memcmp(fn_p, "primitiveMultiDispatch", 22) == 0) {
            return llvmir_prim_multi_dispatch;
        }
        if (fn_len == 23 && memcmp(fn_p, "primitiveCallNextMethod", 23) == 0) {
            return llvmir_prim_call_next_method;
        }
        if (fn_len == 29 && memcmp(fn_p, "primitiveGenericDispatchStats", 29) == 0) {
            return llvmir_prim_generic_dispatch_stats;
        }
        if (fn_len == 26 && memcmp(fn_p, "primitiveGenericFlushCache", 26) == 0) {
            return llvmir_prim_generic_flush_cache;
        }
        if (fn_len == 23 && memcmp(fn_p, "primitiveGenericResolve", 23) == 0) {
            return llvmir_prim_generic_resolve;
        }
        if (fn_len == 26 && memcmp(fn_p, "primitiveGenericResolveAll", 26) == 0) {
            return llvmir_prim_generic_resolve_all;
        }
        return orig;
    }
    if (mod_len == 8 && memcmp(mod_p, "MatrixVM", 8) == 0) {
        if (fn_len > 0) {
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat2x2MulF32"))      return llvmir_matrix_prim_mat2x2_mul_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat2x2MulF64"))      return llvmir_matrix_prim_mat2x2_mul_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat3x3MulF32"))      return llvmir_matrix_prim_mat3x3_mul_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat3x3MulF64"))      return llvmir_matrix_prim_mat3x3_mul_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat4x4MulF32"))      return llvmir_matrix_prim_mat4x4_mul_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat4x4MulF64"))      return llvmir_matrix_prim_mat4x4_mul_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat4x4TransposeF32")) return llvmir_matrix_prim_mat4x4_transpose_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat4x4TransposeF64")) return llvmir_matrix_prim_mat4x4_transpose_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat4x4VecMulF32"))   return llvmir_matrix_prim_mat4x4_vec_mul_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMat4x4VecMulF64"))   return llvmir_matrix_prim_mat4x4_vec_mul_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMatTransposeF32"))   return llvmir_matrix_prim_mat_transpose_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMatTransposeF64"))   return llvmir_matrix_prim_mat_transpose_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveGemmF32"))           return llvmir_matrix_prim_gemm_f32;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveGemmF64"))           return llvmir_matrix_prim_gemm_f64;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveMatrixVMInfo"))      return llvmir_matrix_prim_info;
        }
        return orig;
    }
    if (mod_len == 10 && memcmp(mod_p, "SimdBulkVM", 10) == 0) {
        if (fn_len > 0) {
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32Sum"))          return llvmir_simdbulk_prim_u32_sum;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32Min"))          return llvmir_simdbulk_prim_u32_min;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32Max"))          return llvmir_simdbulk_prim_u32_max;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32Axpy"))         return llvmir_simdbulk_prim_u32_axpy;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32BitAnd"))       return llvmir_simdbulk_prim_u32_bitand;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32BitOr"))        return llvmir_simdbulk_prim_u32_bitor;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32BitXor"))       return llvmir_simdbulk_prim_u32_bitxor;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32Ctpop"))        return llvmir_simdbulk_prim_u32_ctpop;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveU32Hash"))         return llvmir_simdbulk_prim_u32_hash;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveI32Sum"))          return llvmir_simdbulk_prim_i32_sum;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveI32Min"))          return llvmir_simdbulk_prim_i32_min;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveI32Max"))          return llvmir_simdbulk_prim_i32_max;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveI32Axpy"))         return llvmir_simdbulk_prim_i32_axpy;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveF64Sum"))          return llvmir_simdbulk_prim_f64_sum;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveF64Min"))          return llvmir_simdbulk_prim_f64_min;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveF64Max"))          return llvmir_simdbulk_prim_f64_max;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveF64Axpy"))         return llvmir_simdbulk_prim_f64_axpy;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveF64Hash"))         return llvmir_simdbulk_prim_f64_hash;
            if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveSimdBulkVMInfo"))  return llvmir_simdbulk_prim_info;
        }
        return orig;
    }
#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
    void (*live_override)(void) = llvmir_lookup_named_prim_override(mod_p, mod_len, fn_p, fn_len, orig);
    if (live_override != NULL) {
        return live_override;
    }
#endif
    if (mod_len == 9 && memcmp(mod_p, "DelimccVM", 9) == 0) {
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveCaptureStackSlice"))          return llvmir_delimcc_prim_capture_slice;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveResumeOneShotSlice"))         return llvmir_delimcc_prim_resume_one_shot;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveDivorceStackSlice"))          return llvmir_delimcc_prim_divorce_slice;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveIsStackSliceMarried"))        return llvmir_delimcc_prim_is_slice_married;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveSnapshotAndResumeSlice"))     return llvmir_delimcc_prim_snapshot_and_resume_slice;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveResumeRawSlice"))             return llvmir_delimcc_prim_resume_raw_slice;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveCallCCClassifyAndFindPrompt")) return llvmir_delimcc_prim_callcc_classify;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveCaptureCallCCRawSlice"))      return llvmir_delimcc_prim_capture_callcc_raw;
        if (LLVMIR_MATRIX_STR_EQ(fn_p, fn_len, "primitiveReenterCallCCRawSlice"))      return llvmir_delimcc_prim_reenter_callcc_raw;
        return orig;
    }
    if (mod_len <= 0 || fn_len <= 0) {
        return orig;
    }
    /* Stage 3 Matrix2x3Plugin primitives resolve even when FEATURE_PLUGIN_MATRIX2X3=OFF
     * (orig == NULL on native builds): fast paths execute the Stage 3 SIMD kernels directly
     * and fall back to orig when present or primFailCode when absent. */
    if (mod_len == 15 && memcmp(mod_p, "Matrix2x3Plugin", 15) == 0) {
        if (fn_len == 23 && memcmp(fn_p, "primitiveTransformPoint", 23) == 0) {
            g_simd_orig_m23_transform_point = orig;
            return llvmir_simd_prim_m23_transform_point;
        }
        if (fn_len == 26 && memcmp(fn_p, "primitiveTransformRectInto", 26) == 0) {
            g_simd_orig_m23_transform_rect = orig;
            return llvmir_simd_prim_m23_transform_rect;
        }
        if (fn_len == 22 && memcmp(fn_p, "primitiveComposeMatrix", 22) == 0) {
            g_simd_orig_m23_compose = orig;
            return llvmir_simd_prim_m23_compose;
        }
        if (fn_len == 19 && memcmp(fn_p, "primitiveIsIdentity", 19) == 0) {
            g_simd_orig_m23_is_identity = orig;
            return llvmir_simd_prim_m23_is_identity;
        }
        if (fn_len == 26 && memcmp(fn_p, "primitiveIsPureTranslation", 26) == 0) {
            g_simd_orig_m23_is_pure_trans = orig;
            return llvmir_simd_prim_m23_is_pure_trans;
        }
        return orig;
    }
    if (orig == NULL) {
        return NULL;
    }
    if (mod_len == 19 && memcmp(mod_p, "MiscPrimitivePlugin", 19) == 0) {
        if (fn_len == 29 && memcmp(fn_p, "primitiveIndexOfAsciiInString", 29) == 0) {
            g_simd_orig_index_of_ascii = orig;
            return llvmir_simd_prim_index_of_ascii;
        }
        if (fn_len == 26 && memcmp(fn_p, "primitiveFindFirstInString", 26) == 0) {
            g_simd_orig_find_first = orig;
            return llvmir_simd_prim_find_first_in_string;
        }
        if (fn_len == 22 && memcmp(fn_p, "primitiveFindSubstring", 22) == 0) {
            g_simd_orig_find_substring = orig;
            return llvmir_simd_prim_find_substring;
        }
        if (fn_len == 22 && memcmp(fn_p, "primitiveCompareString", 22) == 0) {
            g_simd_orig_compare_string = orig;
            return llvmir_simd_prim_compare_string;
        }
        return orig;
    }
    if (mod_len == 16 && memcmp(mod_p, "FloatArrayPlugin", 16) == 0) {
        if (fn_len == 22 && memcmp(fn_p, "primitiveAddFloatArray", 22) == 0) {
            g_simd_orig_f32_add = orig;
            return llvmir_simd_prim_f32_add;
        }
        if (fn_len == 22 && memcmp(fn_p, "primitiveSubFloatArray", 22) == 0) {
            g_simd_orig_f32_sub = orig;
            return llvmir_simd_prim_f32_sub;
        }
        if (fn_len == 22 && memcmp(fn_p, "primitiveMulFloatArray", 22) == 0) {
            g_simd_orig_f32_mul = orig;
            return llvmir_simd_prim_f32_mul;
        }
        if (fn_len == 22 && memcmp(fn_p, "primitiveDivFloatArray", 22) == 0) {
            g_simd_orig_f32_div = orig;
            return llvmir_simd_prim_f32_div;
        }
        if (fn_len == 18 && memcmp(fn_p, "primitiveAddScalar", 18) == 0) {
            g_simd_orig_f32_add_scalar = orig;
            return llvmir_simd_prim_f32_add_scalar;
        }
        if (fn_len == 18 && memcmp(fn_p, "primitiveSubScalar", 18) == 0) {
            g_simd_orig_f32_sub_scalar = orig;
            return llvmir_simd_prim_f32_sub_scalar;
        }
        if (fn_len == 18 && memcmp(fn_p, "primitiveMulScalar", 18) == 0) {
            g_simd_orig_f32_mul_scalar = orig;
            return llvmir_simd_prim_f32_mul_scalar;
        }
        if (fn_len == 18 && memcmp(fn_p, "primitiveDivScalar", 18) == 0) {
            g_simd_orig_f32_div_scalar = orig;
            return llvmir_simd_prim_f32_div_scalar;
        }
        if (fn_len == 14 && memcmp(fn_p, "primitiveEqual", 14) == 0) {
            g_simd_orig_f32_equal = orig;
            return llvmir_simd_prim_f32_equal;
        }
        if (fn_len == 18 && memcmp(fn_p, "primitiveHashArray", 18) == 0) {
            g_simd_orig_f32_hash = orig;
            return llvmir_simd_prim_f32_hash;
        }
        return orig;
    }
    if (mod_len == 12 && memcmp(mod_p, "BitBltPlugin", 12) == 0) {
        if (fn_len == 17 && memcmp(fn_p, "primitiveCopyBits", 17) == 0) {
            g_simd_orig_bitblt_copy_bits = orig;
            return llvmir_simd_prim_bitblt_copy_bits;
        }
        return orig;
    }
    if (mod_len == 13 && memcmp(mod_p, "LargeIntegers", 13) == 0) {
        if (fn_len == 16 && memcmp(fn_p, "primDigitCompare", 16) == 0) {
            g_simd_orig_li_cmp = orig;
            return llvmir_simd_prim_li_cmp;
        }
        if (fn_len == 12 && memcmp(fn_p, "primDigitAdd", 12) == 0) {
            g_simd_orig_li_add = orig;
            return llvmir_simd_prim_li_add;
        }
        if (fn_len == 17 && memcmp(fn_p, "primDigitSubtract", 17) == 0) {
            g_simd_orig_li_sub = orig;
            return llvmir_simd_prim_li_sub;
        }
        if (fn_len == 25 && memcmp(fn_p, "primDigitMultiplyNegative", 25) == 0) {
            g_simd_orig_li_mul_neg = orig;
            return llvmir_simd_prim_li_mul_neg;
        }
        if (fn_len == 15 && memcmp(fn_p, "primDigitBitAnd", 15) == 0) {
            g_simd_orig_li_bitand = orig;
            return llvmir_simd_prim_li_bitand;
        }
        if (fn_len == 14 && memcmp(fn_p, "primDigitBitOr", 14) == 0) {
            g_simd_orig_li_bitor = orig;
            return llvmir_simd_prim_li_bitor;
        }
        if (fn_len == 15 && memcmp(fn_p, "primDigitBitXor", 15) == 0) {
            g_simd_orig_li_bitxor = orig;
            return llvmir_simd_prim_li_bitxor;
        }
        return orig;
    }
    return orig;
}

/* =========================================================================
 * Main StackInterpreter entry point: launches the LLVM-IR Pass 1 threaded loop
 * ========================================================================= */
sqInt
interpret(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    /* Stack-local per interpret() activation so re-entrant FFI callbacks
     * (which enter nested interpret() and exit via siglongjmp over
     * llvmir_trampoline_run) can NEVER clobber the outer activation's
     * jitBaseRsp or out_* / jitScratch* fields. */
    LLVMIRHotState local_state __attribute__((aligned(64)));
    if (GIV(stackLimit) == 0) {
        return interpretGeneric(LLVMIR_HE_INIT, 0);
    }
    const LLVMIRHotState *prev_synced_hot_state = g_hot_state_synced_ptr;
    llvmir_sync_hot_state(&local_state);
    char *start_ip = GIV(instructionPointer) + 1;
    char *start_sp = GIV(stackPointer);
    char *start_fp = GIV(framePointer);
    Oop   start_m  = (Oop)GIV(method);
#ifdef LLVM_IR_AOT
    /* Slice-resume / re-entry OSR: if resuming inside a hot AOT loop (e.g. after a
     * 20 ms WebAssembly slice yield), re-enter Pass 3 AOT immediately at cur_pc! */
    local_state.out_ip = start_ip;
    local_state.out_sp = start_sp;
    local_state.out_fp = start_fp;
    local_state.out_method = start_m;
    llvmir_aot_check_osr(&local_state);
    if (local_state.aotOutEntry && local_state.aotOutEpoch != g_aot_epoch) {
        local_state.aotOutEntry = NULL;
        local_state.aotOutPc    = 0U;
        local_state.aotOutEpoch = 0ULL;
    }
    if (local_state.aotOutEntry) {
        void *fn_p = local_state.aotOutEntry;
        uint32_t pc = local_state.aotOutPc;
        local_state.aotOutEntry = NULL;
        local_state.aotOutPc    = 0U;
        local_state.aotOutEpoch = 0ULL;
#ifdef __EMSCRIPTEN__
        if (llvmir_rt_wasm_aot_enter(&local_state, fn_p, start_sp, start_fp, start_m, ((pc + 1U) << 8), NULL)) {
            char *sp_push = local_state.out_sp - 8;
            *(Oop *)sp_push = local_state.out_tos;
            start_ip = local_state.out_ip;
            start_sp = sp_push;
            start_fp = local_state.out_fp;
            start_m  = local_state.out_method;
        } else {
            start_ip = local_state.out_ip;
            start_sp = local_state.out_sp;
            start_fp = local_state.out_fp;
            start_m  = local_state.out_method;
        }
#else
        LLVMIRAotFn fn = (LLVMIRAotFn)fn_p;
        int64_t ares = fn(&local_state, start_sp, start_fp, start_m, ((pc + 1U) << 8));
        if (ares != 7) {
            /* Callee finished cleanly: pop start_fp and resume caller in State 0 with result pushed */
            uint32_t fl = *(uint32_t *)(start_fp - 24);
            uint32_t na = (fl >> 8) & 255U;
            char *cfp = *(char **)start_fp;
            assert(cfp != NULL && *(uint8_t *)(start_fp - 22) == 0U);
            char *cip = *(char **)(start_fp + 8);
            char *nsp = start_fp + 16 + (uintptr_t)na * 8U;
            *(Oop *)nsp = (Oop)ares;
            start_ip = cip + 1;
            start_sp = nsp;
            start_fp = cfp;
            start_m  = *(Oop *)(cfp - 8);
        } else {
            start_ip = local_state.out_ip;
            start_sp = local_state.out_sp;
            start_fp = local_state.out_fp;
            start_m  = local_state.out_method;
        }
#endif
    }
#endif
    sqInt interp_res = (sqInt)llvmir_trampoline_run(
        &local_state,
        start_ip,
        start_sp,
        start_fp,
        0,
        start_m);
    if (g_hot_state_synced_ptr == &local_state) {
        g_hot_state_synced_ptr = prev_synced_hot_state;
    }
    return interp_res;
}
