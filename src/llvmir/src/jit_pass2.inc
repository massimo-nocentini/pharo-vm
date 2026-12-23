/* jit_pass2.inc - Zero-LLVM-at-runtime Pass 2 Copy-and-Patch Baseline JIT
 *                 for Pharo's native Spur64 StackInterpreter (x86-64 & AArch64).
 *
 * Included from runtime_bridge.inc ONLY when -DLLVM_IR_JIT=1 is enabled.
 * Uses build-time extracted stencils (`stencils_x86_64.h` or `stencils_aarch64.h`,
 * lowered from the exact same `canonical.ll` as Pass 1).
 *
 * Design invariants:
 *   1. Strict W^X: 4 MB RX code slab + adjacent 4 MB RW data/PIC slab.
 *      No page is ever simultaneously PROT_WRITE | PROT_EXEC; runtime PIC
 *      updates touch ONLY the RW slab.
 *   2. Zero JIT code addresses on the C stack or StackPages: all cold paths
 *      `musttail` into permanent static VM-CC thunks in interp_pass1.o whose
 *      wrappers reset sp (and x30 on AArch64) to vm->jitBaseRsp(/jitBaseLr),
 *      so arena flushes (fullGC / become: / primitiveFlushCache) are O(1) and
 *      100% memory-safe.
 *   3. Zero raw Spur64 heap oops embedded in RX code pages: literals load
 *      live from `%method`, and `cur_ip`/`caller_ip` compute `%method + off`.
 *   4. Uniform StackInterpreter StackPage frame layout across Pass 1 and
 *      Pass 2 (Context marriage, Debugger, NLR, FullBlockClosure, FFI).
 */
#ifndef PHARO_LLVMIR_JIT_PASS2_INC
#define PHARO_LLVMIR_JIT_PASS2_INC

#if defined(__aarch64__) || defined(_M_ARM64)
#define LLVMIR_JIT_AARCH64 1
#include "stencils_aarch64.h"
#elif defined(__x86_64__) || defined(_M_X64)
#define LLVMIR_JIT_X86_64 1
#include "stencils_x86_64.h"
#else
#error "LLVM-IR Pass 2 JIT requires 64-bit x86_64 or aarch64"
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <pthread.h>
#include <sys/syscall.h>
#endif
#if defined(__APPLE__) && defined(LLVMIR_JIT_AARCH64)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

/* =========================================================================
 * External permanent ghccc thunks & helpers in interp_pass1.o
 * ========================================================================= */
extern void llvmir_thunk_generic_s0(void);
extern void llvmir_thunk_generic_s1(void);
extern void llvmir_thunk_arith_mixed_s0(void);
extern void llvmir_thunk_arith_mixed_s1(void);
extern void llvmir_thunk_float_box(void);
extern void llvmir_thunk_marry_this_context(void);
extern void llvmir_thunk_marry_for_closure(void);
extern void llvmir_thunk_context_ivar(void);
extern void llvmir_jit_thunk_marry_fcl_s0(void);
extern void llvmir_jit_thunk_marry_fcl_s1(void);
extern void llvmir_jit_thunk_marry_ctx(void);
extern void llvmir_jit_thunk_ctx_ivar(void);
extern void llvmir_thunk_overflow(void);
extern void llvmir_thunk_events(void);
extern void llvmir_thunk_return(void);
extern void llvmir_thunk_caller_return(void);
extern void llvmir_jit_thunk_return_miss(void);
extern void llvmir_jit_resume_p1_s1(void);
extern void llvmir_jit_thunk_pic_miss(void);
extern void llvmir_jit_callee_tierup_stub(void);
extern void llvmir_send_0(void);
extern void llvmir_send_1(void);
extern void llvmir_send_2(void);
extern void llvmir_send_dyn(void);
extern void llvmir_send_super(void);
extern void llvmir_closure_0(void);
extern void llvmir_closure_1(void);
extern void * const llvmir_jit_quick_stubs[40];

/* Direct hardware-RSB PIC primitive & FullBlockClosure stubs (interp_pass1.o) */
extern void llvmir_jit_prim_fallback_0(void);
extern void llvmir_jit_prim_fallback_1(void);
extern void llvmir_jit_prim_fallback_2(void);
extern void llvmir_jit_prim_fallback_3(void);
extern void llvmir_jit_prim_fallback_4(void);
extern void llvmir_jit_prim_class(void);
extern void llvmir_jit_prim_as_float(void);
extern void llvmir_jit_prim_hash_multiply(void);
extern void llvmir_jit_prim_imm_as_int(void);
extern void llvmir_jit_prim_id_hash(void);
extern void llvmir_jit_prim_size(void);
extern void llvmir_jit_prim_clone(void);
extern void llvmir_jit_prim_basic_new(void);
extern void llvmir_jit_prim_bitxor(void);
extern void llvmir_jit_prim_bitand(void);
extern void llvmir_jit_prim_bitor(void);
extern void llvmir_jit_prim_bitshift(void);
extern void llvmir_jit_prim_add(void);
extern void llvmir_jit_prim_sub(void);
extern void llvmir_jit_prim_mul(void);
extern void llvmir_jit_prim_mod(void);
extern void llvmir_jit_prim_intdiv(void);
extern void llvmir_jit_prim_lt(void);
extern void llvmir_jit_prim_gt(void);
extern void llvmir_jit_prim_le(void);
extern void llvmir_jit_prim_ge(void);
extern void llvmir_jit_prim_eq(void);
extern void llvmir_jit_prim_ne(void);
extern void llvmir_jit_prim_basic_new_arg(void);
extern void llvmir_jit_prim_as_char(void);
extern void llvmir_jit_prim_smi_as_char(void);
extern void llvmir_jit_prim_identical(void);
extern void llvmir_jit_prim_not_identical(void);
extern void llvmir_jit_prim_at(void);
extern void llvmir_jit_prim_string_at(void);
extern void llvmir_jit_prim_object_at(void);
extern void llvmir_jit_prim_string_compare(void);
extern void llvmir_jit_prim_at_put(void);
extern void llvmir_jit_prim_string_at_put(void);
extern void llvmir_jit_prim_string_hash(void);
extern void llvmir_jit_prim_index_of_ascii(void);
extern void llvmir_jit_prim_string_replace(void);
extern void llvmir_jit_pic_block_0(void);
extern void llvmir_jit_pic_block_0_nocs(void);
extern void llvmir_jit_pic_block_1(void);
extern void llvmir_jit_pic_block_2(void);
extern void llvmir_jit_prim_make_point(void);
extern void llvmir_jit_prim_truncated(void);
extern void llvmir_jit_prim_int_at(void);
extern void llvmir_jit_prim_int_at_put(void);
extern void llvmir_jit_prim_perform_0(void);
extern void llvmir_jit_prim_perform_1(void);
extern void llvmir_jit_prim_perform_with_args(void);
extern void llvmir_jit_mega_send_0(void);
extern void llvmir_jit_mega_send_1(void);
extern void llvmir_jit_mega_send_2(void);

/* =========================================================================
 * W^X Slab Arena & Metadata Tables (demand-paged: untouched pages use 0 RSS)
 * ========================================================================= */
#define LLVMIR_JIT_CODE_BYTES   (16U * 1024U * 1024U)
#define LLVMIR_JIT_MIN_CODE_BYTES (32U * 1024U)
#define LLVMIR_JIT_DATA_BYTES   (8U  * 1024U * 1024U)
#define LLVMIR_JIT_MAX_METHODS  16384U
#define LLVMIR_JIT_MHASH_SIZE   32768U
#define LLVMIR_JIT_MHASH_MASK   (LLVMIR_JIT_MHASH_SIZE - 1U)
#define LLVMIR_JIT_MAX_BC       2048U
#define LLVMIR_JIT_MAX_INSNS    1024U

enum {
    LLVMIR_TH_GENERIC_S0 = 0,
    LLVMIR_TH_GENERIC_S1,
    LLVMIR_TH_ARITH_S0,
    LLVMIR_TH_ARITH_S1,
    LLVMIR_TH_FLOAT_BOX,
    LLVMIR_TH_MARRY_CTX,
    LLVMIR_TH_MARRY_FCL,
    LLVMIR_TH_MARRY_FCL_S0,
    LLVMIR_TH_MARRY_FCL_S1,
    LLVMIR_TH_CTX_IVAR,
    LLVMIR_TH_OVERFLOW,
    LLVMIR_TH_EVENTS,
    LLVMIR_TH_RETURN,
    LLVMIR_TH_CALLER_RETURN,
    LLVMIR_TH_RETURN_MISS,
    LLVMIR_TH_PIC_MISS,
    LLVMIR_TH_MEGA_SEND_0,
    LLVMIR_TH_MEGA_SEND_1,
    LLVMIR_TH_MEGA_SEND_2,
    LLVMIR_TH_SEND_0,
    LLVMIR_TH_SEND_1,
    LLVMIR_TH_SEND_2,
    LLVMIR_TH_SEND_DYN,
    LLVMIR_TH_SEND_SUPER,
    LLVMIR_TH_CLOSURE_0,
    LLVMIR_TH_CLOSURE_1,
    LLVMIR_TH_COUNT
};

typedef struct LLVMIRJitPcEntry {
    uint16_t bc_off;    /* byte offset from method oop */
    uint16_t code_off;  /* byte offset from jit->code */
    uint8_t  in_tos;    /* 0 or 1 */
    uint8_t  is_send;   /* 1: bc_off == caller_ip_off, code_off == resume_pc */
    uint16_t pad;
} LLVMIRJitPcEntry;

enum {
    LLVMIR_PIC_META_OVERFLOWED = LLVMIR_PIC_FLAG_OVERFLOWED,
    LLVMIR_PIC_META_IS_SUPER   = LLVMIR_PIC_FLAG_IS_SUPER
};

typedef struct LLVMIRJitPicMeta {
    uint16_t bc_off;          /* 0-based byte offset into method bytecodes */
    uint8_t  nargs;
    uint8_t  state;           /* LLVMIR_PIC_STATE_* */
    uint32_t flags;           /* LLVMIR_PIC_FLAG_* (overflowed, is_super, generic, arg0_mono, arg1_mono, predicated) */
    uint32_t rcvr_class_idx;  /* 0 if empty or poly */
    uint32_t callee_prim_idx; /* 0 for pure Smalltalk or empty/poly */
    uint64_t callee_header_oop;
    uint64_t callee_hash;
    uint32_t callee_bc_len;
    uint32_t arg0_class_idx;  /* 0 if unused, empty, or polymorphic */
    uint32_t arg1_class_idx;  /* 0 if unused, empty, or polymorphic */
    uint32_t pad0;
    uint64_t callee_lit_hash;
} LLVMIRJitPicMeta;

typedef struct LLVMIRJitMethod {
    Oop               method;
    uint8_t          *code;        /* Entry 0 (PC 0, already-framed: Pass 1 / OSR / ReturnMap) */
    uint8_t          *jit_entry;   /* Entry 1 (specialized prologue -> falls straight into code!) */
    uint32_t          code_size;
    uint16_t          num_pcs;
    uint16_t          num_pics;
    uint8_t           valid;
    uint8_t           in_newspace;
    uint8_t           has_aot_key;
    uint8_t           hints;       /* LLVMIR_JIT_HINT_* read when `method` was compiled */
    uint32_t          hot_score;
    uint32_t          osr_count;
#ifdef LLVM_IR_AOT
    uint32_t          snapshotted_score;
    uint32_t          snapshotted_osr;
    uint32_t          key_bc_len;
    uint32_t          pad1;
    uint64_t          key_header_oop;
    uint64_t          key_hash;
    uint64_t          key_lit_hash;
    uint64_t          pic_epoch;
    uint64_t          entry_epoch;
    uint32_t          entry_rcvr_ci;
    uint32_t          entry_arg_ci[4];
    uint8_t           entry_mono_mask;
    uint8_t           entry_nargs;
    uint16_t          entry_pad;
#endif
    LLVMIRJitPcEntry *pcs;
    LLVMIRPic        *pics;
    LLVMIRJitPicMeta *pic_meta;
} LLVMIRJitMethod;

#define LLVMIR_JIT_MAX_PENDING_PICS 4096U
static LLVMIRPicSlot *g_jit_pending_pics[LLVMIR_JIT_MAX_PENDING_PICS];
static uint32_t       g_jit_pending_pic_cnt = 0;
static uint8_t        g_jit_pending_pic_overflow = 0;
static uint32_t       g_jit_pic_evict_rr = 0;

static uint8_t  *g_jit_code_base = NULL;
/* Bytes of the code arena that are used before it is flushed: LLVMIR_JIT_CODE_BYTES, or less when a
 * test sets LLVMIR_JIT_ARENA_KB to provoke flushes (see llvmir_jit_read_arena_limit). */
static uint32_t  g_jit_code_limit = LLVMIR_JIT_CODE_BYTES;
static uint8_t  *g_jit_code_rw = NULL;
static ptrdiff_t g_jit_rw_delta = 0;
static uint8_t  *g_jit_data_base = NULL;
static uint64_t *g_jit_shared_thunks = NULL;
static size_t    g_jit_page_size = 4096;
static uint32_t  g_jit_code_used = 0;
static uint32_t  g_jit_data_used = 0;
static uint32_t  g_jit_num_methods = 0;
static uint8_t   g_jit_has_newspace_refs = 0;
static uint8_t   g_jit_stats_registered = 0;
static uint8_t   g_jit_perf_map_enabled = 0;
static FILE     *g_jit_perf_map_file = NULL;
static pid_t     g_jit_perf_map_pid = 0;

static LLVMIRJitMethod    g_jit_methods[LLVMIR_JIT_MAX_METHODS];
static int32_t            g_jit_mhash[LLVMIR_JIT_MHASH_SIZE];
static Oop                g_jit_declined_blk[256];

static inline LLVMIRJitPicMeta *
llvmir_jit_find_pic_meta(LLVMIRJitMethod *caller_jm, LLVMIRPic *pic)
{
    if (!caller_jm || !caller_jm->valid || !caller_jm->pics || !caller_jm->pic_meta || !pic) {
        return NULL;
    }
    if (pic >= caller_jm->pics && pic < caller_jm->pics + caller_jm->num_pics) {
        return &caller_jm->pic_meta[(uint32_t)(pic - caller_jm->pics)];
    }
    return NULL;
}

#ifdef LLVM_IR_AOT
/* =========================================================================
 * Pass 2 Persistent GC-Safe Hotness & Monomorphic PIC Telemetry Side Table
 *   - Fixed static storage (0 heap allocations, 0 raw Spur64 oops!).
 *   - Keyed by pure integer (header_oop, hash, bc_len) so GC snapshots
 *     never dereference a single Spur64 object!
 *   - Bounded 32-slot linear probe window with cold-entry eviction.
 * ========================================================================= */
#define LLVMIR_P2_TELEM_SIZE      2048U
#define LLVMIR_P2_TELEM_MASK      (LLVMIR_P2_TELEM_SIZE - 1U)
#define LLVMIR_P2_TELEM_PROBE     32U
#define LLVMIR_P2_TELEM_MAX_PICS  16U

typedef struct LLVMIRP2TelemEntry {
    uint8_t                used;
    uint8_t                pad0;
    uint16_t               num_pic_sites;
    uint32_t               bc_len;
    uint64_t               header_oop;
    uint64_t               hash;
    uint64_t               lit_hash;
    uint64_t               hot_score;
    uint32_t               osr_count;
    uint32_t               pad1;
    uint64_t               last_seen_seq;
    uint64_t               pic_epoch;
    uint64_t               entry_epoch;
    uint32_t               entry_rcvr_ci;
    uint32_t               entry_arg_ci[4];
    uint8_t                entry_mono_mask;
    uint8_t                entry_nargs;
    uint16_t               entry_pad;
    LLVMIRPicSiteProfileV4 pic_sites[LLVMIR_P2_TELEM_MAX_PICS];
} LLVMIRP2TelemEntry;

static LLVMIRP2TelemEntry    g_p2_telemetry[LLVMIR_P2_TELEM_SIZE];
static uint64_t              g_p2_telem_seq = 0ULL;
static LLVMIRHotMethodRecord g_p2_hot_scratch[LLVMIR_P2_TELEM_SIZE];

static LLVMIRP2TelemEntry *
llvmir_p2_telemetry_find(uint64_t header_oop, uint64_t hash, uint32_t bc_len, uint64_t lit_hash,
                         int create, uint64_t incoming_score)
{
    uint64_t mix = hash ^ (lit_hash * 0x9E3779B97F4A7C15ULL);
    uint32_t start = (uint32_t)((mix ^ (mix >> 32)) & LLVMIR_P2_TELEM_MASK);
    LLVMIRP2TelemEntry *empty_slot = NULL;
    LLVMIRP2TelemEntry *victim = NULL;
    for (uint32_t step = 0U; step < LLVMIR_P2_TELEM_PROBE; step++) {
        LLVMIRP2TelemEntry *e = &g_p2_telemetry[(start + step) & LLVMIR_P2_TELEM_MASK];
        if (e->used) {
            if (e->hash == hash && e->header_oop == header_oop
                && e->bc_len == bc_len && e->lit_hash == lit_hash) {
                return e;
            }
            if (create) {
                if (!victim
                    || (e->hot_score < victim->hot_score)
                    || (e->hot_score == victim->hot_score && e->last_seen_seq < victim->last_seen_seq)) {
                    victim = e;
                }
            }
        } else if (create && !empty_slot) {
            empty_slot = e;
        }
    }
    if (!create) return NULL;
    LLVMIRP2TelemEntry *dst = empty_slot;
    if (!dst) {
        if (!victim) return NULL;
        if (victim->hot_score > incoming_score
            && (victim->pic_epoch == g_aot_epoch || victim->entry_epoch == g_aot_epoch)) {
            return NULL;
        }
        dst = victim;
    }
    memset(dst, 0, sizeof(*dst));
    dst->used       = 1U;
    dst->header_oop = header_oop;
    dst->hash       = hash;
    dst->bc_len     = bc_len;
    dst->lit_hash   = lit_hash;
    return dst;
}

static void
llvmir_p2_telemetry_copy_meta_to_profile_v4(LLVMIRPicSiteProfileV4 *dst, const LLVMIRJitPicMeta *src)
{
    dst->bc_off            = src->bc_off;
    dst->nargs             = src->nargs;
    dst->state             = src->state;
    dst->rcvr_class_idx    = src->rcvr_class_idx;
    dst->callee_header_oop = src->callee_header_oop;
    dst->callee_hash       = src->callee_hash;
    dst->callee_bc_len     = src->callee_bc_len;
    dst->callee_prim_idx   = src->callee_prim_idx;
    dst->callee_lit_hash   = src->callee_lit_hash;
    dst->arg0_class_idx    = src->arg0_class_idx;
    dst->arg1_class_idx    = src->arg1_class_idx;
    dst->pic_flags         = src->flags;
    dst->pad               = 0U;
}

static void
llvmir_p2_telemetry_copy_meta_to_profile(LLVMIRPicSiteProfile *dst, const LLVMIRJitPicMeta *src)
{
    dst->bc_off            = src->bc_off;
    dst->nargs             = src->nargs;
    dst->state             = src->state;
    dst->rcvr_class_idx    = src->rcvr_class_idx;
    dst->callee_header_oop = src->callee_header_oop;
    dst->callee_hash       = src->callee_hash;
    dst->callee_bc_len     = src->callee_bc_len;
    dst->callee_prim_idx   = src->callee_prim_idx;
    dst->callee_lit_hash   = src->callee_lit_hash;
}

static void
llvmir_p2_telemetry_mark_poly_v4(LLVMIRPicSiteProfileV4 *dst, uint16_t bc_off, uint8_t nargs, uint32_t sticky_flags)
{
    dst->bc_off            = bc_off;
    dst->nargs             = nargs;
    dst->state             = LLVMIR_PIC_STATE_POLY;
    dst->rcvr_class_idx    = 0U;
    dst->callee_header_oop = 0ULL;
    dst->callee_hash       = 0ULL;
    dst->callee_bc_len     = 0U;
    dst->callee_prim_idx   = 0U;
    dst->callee_lit_hash   = 0ULL;
    dst->arg0_class_idx    = 0U;
    dst->arg1_class_idx    = 0U;
    dst->pic_flags         = sticky_flags & ~(LLVMIR_PIC_FLAG_ARG0_MONO | LLVMIR_PIC_FLAG_ARG1_MONO);
    dst->pad               = 0U;
}

static void
llvmir_p2_telemetry_merge_site(LLVMIRPicSiteProfileV4 *dst, const LLVMIRJitPicMeta *src)
{
    if (src->state == LLVMIR_PIC_STATE_EMPTY) {
        return; /* Preserve any prior observation from the same epoch */
    }
    uint32_t sticky = (dst->pic_flags | src->flags)
                    & (LLVMIR_PIC_FLAG_OVERFLOWED | LLVMIR_PIC_FLAG_IS_SUPER
                       | LLVMIR_PIC_FLAG_GENERIC | LLVMIR_PIC_FLAG_PREDICATED);
    if (dst->state == LLVMIR_PIC_STATE_POLY || src->state == LLVMIR_PIC_STATE_POLY
        || ((sticky & LLVMIR_PIC_FLAG_GENERIC) != 0U && src->nargs > 2U)) {
        llvmir_p2_telemetry_mark_poly_v4(dst, src->bc_off, src->nargs, sticky);
        return;
    }
    if (dst->state == LLVMIR_PIC_STATE_EMPTY) {
        llvmir_p2_telemetry_copy_meta_to_profile_v4(dst, src);
        return;
    }
    if (dst->rcvr_class_idx != src->rcvr_class_idx) {
        llvmir_p2_telemetry_mark_poly_v4(dst, src->bc_off, src->nargs, sticky);
        return;
    }
    /* Same receiver class across snapshots: intersect arg0/arg1 monomorphism */
    uint32_t a0 = 0U, a1 = 0U;
    uint32_t merged_flags = sticky;
    if ((dst->pic_flags & LLVMIR_PIC_FLAG_ARG0_MONO) != 0U
        && (src->flags & LLVMIR_PIC_FLAG_ARG0_MONO) != 0U
        && dst->arg0_class_idx != 0U && dst->arg0_class_idx == src->arg0_class_idx) {
        a0 = dst->arg0_class_idx;
        merged_flags |= LLVMIR_PIC_FLAG_ARG0_MONO;
    }
    if ((dst->pic_flags & LLVMIR_PIC_FLAG_ARG1_MONO) != 0U
        && (src->flags & LLVMIR_PIC_FLAG_ARG1_MONO) != 0U
        && dst->arg1_class_idx != 0U && dst->arg1_class_idx == src->arg1_class_idx) {
        a1 = dst->arg1_class_idx;
        merged_flags |= LLVMIR_PIC_FLAG_ARG1_MONO;
    }
    /* For generic multi-dispatch sites, if the winning target method or a dispatched
     * argument class became polymorphic, mark the site POLY so caller-side speculation
     * never assumes a single winning rule for varying argument types. */
    if ((sticky & LLVMIR_PIC_FLAG_GENERIC) != 0U) {
        if (dst->callee_hash != src->callee_hash
            || dst->callee_header_oop != src->callee_header_oop
            || dst->callee_lit_hash != src->callee_lit_hash
            || (src->nargs >= 1U && (merged_flags & LLVMIR_PIC_FLAG_ARG0_MONO) == 0U)
            || (src->nargs >= 2U && (merged_flags & LLVMIR_PIC_FLAG_ARG1_MONO) == 0U)) {
            llvmir_p2_telemetry_mark_poly_v4(dst, src->bc_off, src->nargs, sticky);
            return;
        }
    }
    llvmir_p2_telemetry_copy_meta_to_profile_v4(dst, src);
    dst->arg0_class_idx = a0;
    dst->arg1_class_idx = a1;
    dst->pic_flags      = merged_flags;
}

static inline uint32_t
llvmir_p2_oop_class_idx(Oop o)
{
    uint32_t tag = (uint32_t)((uint64_t)o & 7ULL);
    if (tag != 0U) return tag;
    if (o == 0) return 0U;
    uint32_t ci = (*(const uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
    return (ci == SPUR_FWD_PUN) ? 0U : ci;
}

static void
llvmir_jit_merge_entry_sample(LLVMIRJitMethod *jm, uint32_t na, uint32_t rci, const uint32_t aci[4], uint8_t mask)
{
    if (!jm || !jm->valid || rci == 0U) return;
    uint32_t lim = (na < 4U) ? na : 4U;
    if (jm->entry_epoch != g_aot_epoch || (jm->entry_mono_mask & 0x80U) == 0U) {
        jm->entry_epoch     = g_aot_epoch;
        jm->entry_rcvr_ci   = rci;
        jm->entry_nargs     = (uint8_t)na;
        jm->entry_mono_mask = (uint8_t)(mask | 0x80U);
        for (uint32_t k = 0U; k < 4U; k++) jm->entry_arg_ci[k] = aci[k];
        return;
    }
    if (jm->entry_rcvr_ci != rci) {
        jm->entry_rcvr_ci = 0U;
        jm->entry_mono_mask &= (uint8_t)~1U;
    }
    int init_hi_args = ((jm->entry_mono_mask & 0x40U) != 0U);
    if (init_hi_args) {
        jm->entry_mono_mask &= (uint8_t)~0x40U;
    }
    for (uint32_t k = 0U; k < lim; k++) {
        uint8_t bit = (uint8_t)(1U << (k + 1U));
        if (init_hi_args && k >= 2U) {
            jm->entry_arg_ci[k] = aci[k];
            if ((mask & bit) != 0U && aci[k] != 0U) {
                jm->entry_mono_mask |= bit;
            }
            continue;
        }
        if ((jm->entry_mono_mask & bit) != 0U && (aci[k] == 0U || jm->entry_arg_ci[k] != aci[k])) {
            jm->entry_arg_ci[k] = 0U;
            jm->entry_mono_mask &= (uint8_t)~bit;
        }
    }
}

static void
llvmir_jit_meet_pending_pic_slot(LLVMIRJitMethod *jm, uint32_t na, const LLVMIRPicSlot *ps)
{
    if (!jm || !jm->valid || !ps) return;
    uint32_t rci = ps->class_tag & SPUR_CLASS_INDEX_MASK;
    if (rci == 0U) return;
    uint32_t a0 = (na >= 1U) ? ((uint32_t)(ps->reserved & 0xFFFFFFFFULL) & SPUR_CLASS_INDEX_MASK) : 0U;
    uint32_t a1 = (na >= 2U) ? ((uint32_t)((ps->reserved >> 32) & 0xFFFFFFFFULL) & SPUR_CLASS_INDEX_MASK) : 0U;
    if (jm->entry_epoch != g_aot_epoch || (jm->entry_mono_mask & 0x80U) == 0U) {
        jm->entry_epoch     = g_aot_epoch;
        jm->entry_rcvr_ci   = rci;
        jm->entry_nargs     = (uint8_t)na;
        jm->entry_arg_ci[0] = a0;
        jm->entry_arg_ci[1] = a1;
        jm->entry_arg_ci[2] = 0U;
        jm->entry_arg_ci[3] = 0U;
        jm->entry_mono_mask = (uint8_t)(0x80U
                            | ((na > 2U) ? 0x40U : 0U)
                            | 1U
                            | (a0 != 0U ? 2U : 0U)
                            | (a1 != 0U ? 4U : 0U));
        return;
    }
    if (jm->entry_rcvr_ci != rci) {
        jm->entry_rcvr_ci = 0U;
        jm->entry_mono_mask &= (uint8_t)~1U;
    }
    if (na >= 1U && (jm->entry_mono_mask & 2U) != 0U && (a0 == 0U || jm->entry_arg_ci[0] != a0)) {
        jm->entry_arg_ci[0] = 0U;
        jm->entry_mono_mask &= (uint8_t)~2U;
    }
    if (na >= 2U && (jm->entry_mono_mask & 4U) != 0U && (a1 == 0U || jm->entry_arg_ci[1] != a1)) {
        jm->entry_arg_ci[1] = 0U;
        jm->entry_mono_mask &= (uint8_t)~4U;
    }
}

static void
llvmir_jit_record_frame_types(LLVMIRJitMethod *jm, Oop m, const char *fp)
{
    if (!jm || !jm->valid || !fp || !OOP_IS_PTR(m)) return;
    if (*(const Oop *)(fp - 8) != m || *(const uint8_t *)(fp - 22) != 0U) return;
    uint64_t hd = *(const uint64_t *)((const char *)(uintptr_t)m + 8U);
    uint32_t na = (uint32_t)((hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    uint32_t rci = llvmir_p2_oop_class_idx(*(const Oop *)(fp + SPUR_FOX_IF_RECEIVER));
    if (rci == 0U) return;
    uint32_t aci[4] = { 0U, 0U, 0U, 0U };
    uint8_t mask = 1U;
    uint32_t lim = (na < 4U) ? na : 4U;
    for (uint32_t k = 0U; k < lim; k++) {
        Oop ao = *(const Oop *)(fp + 8 + (size_t)(na - k) * 8U);
        uint32_t ci = llvmir_p2_oop_class_idx(ao);
        aci[k] = ci;
        if (ci != 0U) mask |= (uint8_t)(1U << (k + 1U));
    }
    llvmir_jit_merge_entry_sample(jm, na, rci, aci, mask);
}

static void
llvmir_jit_record_call_types(LLVMIRJitMethod *jm, uint32_t na, const char *sp)
{
    if (!jm || !jm->valid || !sp) return;
    uint32_t rci = llvmir_p2_oop_class_idx(*(const Oop *)(sp + (size_t)na * 8U));
    if (rci == 0U) return;
    uint32_t aci[4] = { 0U, 0U, 0U, 0U };
    uint8_t mask = 1U;
    uint32_t lim = (na < 4U) ? na : 4U;
    for (uint32_t k = 0U; k < lim; k++) {
        Oop ao = *(const Oop *)(sp + (size_t)(na - 1U - k) * 8U);
        uint32_t ci = llvmir_p2_oop_class_idx(ao);
        aci[k] = ci;
        if (ci != 0U) mask |= (uint8_t)(1U << (k + 1U));
    }
    llvmir_jit_merge_entry_sample(jm, na, rci, aci, mask);
}

static void
llvmir_p2_telemetry_merge_entry_types(LLVMIRP2TelemEntry *e, const LLVMIRJitMethod *jm)
{
    if (!e || !jm || jm->entry_epoch != g_aot_epoch || (jm->entry_mono_mask & 0x80U) == 0U) return;
    int jm_hi_unsampled = ((jm->entry_mono_mask & 0x40U) != 0U);
    if (e->entry_epoch != g_aot_epoch || (e->entry_mono_mask & 0x80U) == 0U) {
        e->entry_epoch     = g_aot_epoch;
        e->entry_rcvr_ci   = jm->entry_rcvr_ci;
        e->entry_nargs     = jm->entry_nargs;
        e->entry_mono_mask = (uint8_t)((jm->entry_mono_mask & (31U | 0x40U)) | 0x80U);
        for (uint32_t k = 0U; k < 4U; k++) e->entry_arg_ci[k] = jm->entry_arg_ci[k];
        return;
    }
    if ((e->entry_mono_mask & 1U) != 0U) {
        if ((jm->entry_mono_mask & 1U) == 0U || e->entry_rcvr_ci != jm->entry_rcvr_ci) {
            e->entry_rcvr_ci = 0U;
            e->entry_mono_mask &= (uint8_t)~1U;
        }
    }
    int e_init_hi = (!jm_hi_unsampled && (e->entry_mono_mask & 0x40U) != 0U);
    if (e_init_hi) {
        e->entry_mono_mask &= (uint8_t)~0x40U;
    }
    uint32_t lim = (jm->entry_nargs < 4U) ? jm->entry_nargs : 4U;
    for (uint32_t k = 0U; k < lim; k++) {
        uint8_t bit = (uint8_t)(1U << (k + 1U));
        if (k >= 2U && jm_hi_unsampled) {
            continue;
        }
        if (k >= 2U && e_init_hi) {
            e->entry_arg_ci[k] = jm->entry_arg_ci[k];
            if ((jm->entry_mono_mask & bit) != 0U && jm->entry_arg_ci[k] != 0U) {
                e->entry_mono_mask |= bit;
            }
            continue;
        }
        if ((e->entry_mono_mask & bit) != 0U) {
            if ((jm->entry_mono_mask & bit) == 0U || e->entry_arg_ci[k] != jm->entry_arg_ci[k]) {
                e->entry_arg_ci[k] = 0U;
                e->entry_mono_mask &= (uint8_t)~bit;
            }
        }
    }
}

static void
llvmir_p2_fill_entry_profile_v4(LLVMIRPicSiteProfileV4 *dst, uint8_t nargs, uint8_t mask,
                                uint32_t rci, const uint32_t aci[4])
{
    memset(dst, 0, sizeof(*dst));
    dst->bc_off         = 0xFFFFU;
    dst->nargs          = nargs;
    dst->state          = LLVMIR_PIC_STATE_EMPTY;
    dst->rcvr_class_idx = (mask & 1U) ? rci : 0U;
    dst->arg0_class_idx = (mask & 2U) ? aci[0] : 0U;
    dst->arg1_class_idx = (mask & 4U) ? aci[1] : 0U;
    dst->callee_prim_idx = (mask & 8U) ? aci[2] : 0U;
    dst->callee_bc_len   = (mask & 16U) ? aci[3] : 0U;
    dst->pic_flags      = ((mask & 2U) ? LLVMIR_PIC_FLAG_ARG0_MONO : 0U)
                        | ((mask & 4U) ? LLVMIR_PIC_FLAG_ARG1_MONO : 0U)
                        | ((uint32_t)(mask & 31U) << 8);
}

static void
llvmir_p2_telemetry_snapshot_method(LLVMIRJitMethod *jm)
{
    if (!jm || !jm->valid || !jm->has_aot_key) return;
    uint32_t d_score = (uint32_t)(jm->hot_score - jm->snapshotted_score);
    uint32_t d_osr   = (uint32_t)(jm->osr_count - jm->snapshotted_osr);
    /* Avoid creating a brand-new 0-score entry right after reset_telemetry(),
     * while preserving valid current-epoch entry signatures across Scavenge JIT flushes. */
    int create = (jm->hot_score != 0U || jm->osr_count != 0U
                  || (jm->entry_epoch == g_aot_epoch && (jm->entry_mono_mask & 0x80U) != 0U));
    LLVMIRP2TelemEntry *e = llvmir_p2_telemetry_find(
        jm->key_header_oop, jm->key_hash, jm->key_bc_len, jm->key_lit_hash,
        create, (uint64_t)jm->hot_score);
    if (!e) return;

    e->hot_score += (uint64_t)d_score;
    e->osr_count += d_osr;
    e->last_seen_seq = ++g_p2_telem_seq;
    jm->snapshotted_score = jm->hot_score;
    jm->snapshotted_osr   = jm->osr_count;
    llvmir_p2_telemetry_merge_entry_types(e, jm);

    if (jm->pic_meta && jm->num_pics > 0U && jm->pic_epoch == g_aot_epoch) {
        uint16_t n = jm->num_pics;
        if (n > LLVMIR_P2_TELEM_MAX_PICS) n = LLVMIR_P2_TELEM_MAX_PICS;
        if (e->pic_epoch == g_aot_epoch && e->num_pic_sites == n) {
            for (uint16_t p = 0U; p < n; p++) {
                if (e->pic_sites[p].bc_off == jm->pic_meta[p].bc_off) {
                    llvmir_p2_telemetry_merge_site(&e->pic_sites[p], &jm->pic_meta[p]);
                } else {
                    llvmir_p2_telemetry_copy_meta_to_profile_v4(&e->pic_sites[p], &jm->pic_meta[p]);
                }
            }
        } else {
            e->pic_epoch = g_aot_epoch;
            e->num_pic_sites = n;
            for (uint16_t p = 0U; p < n; p++) {
                llvmir_p2_telemetry_copy_meta_to_profile_v4(&e->pic_sites[p], &jm->pic_meta[p]);
            }
        }
    }
}

static void
llvmir_p2_telemetry_snapshot_all(void)
{
    for (uint32_t i = 0U; i < g_jit_num_methods; i++) {
        if (g_jit_methods[i].valid && g_jit_methods[i].has_aot_key) {
            llvmir_p2_telemetry_snapshot_method(&g_jit_methods[i]);
        }
    }
}

static void
llvmir_p2_telemetry_invalidate_key(uint64_t header_oop, uint64_t hash, uint32_t bc_len, uint64_t lit_hash)
{
    LLVMIRP2TelemEntry *e = llvmir_p2_telemetry_find(header_oop, hash, bc_len, lit_hash, 0, 0ULL);
    if (e) {
        memset(e, 0, sizeof(*e));
    }
}

static void
llvmir_p2_telemetry_reset(void)
{
    memset(g_p2_telemetry, 0, sizeof(g_p2_telemetry));
    g_p2_telem_seq = 0ULL;
    for (uint32_t i = 0U; i < g_jit_num_methods; i++) {
        g_jit_methods[i].hot_score         = 0U;
        g_jit_methods[i].osr_count         = 0U;
        g_jit_methods[i].snapshotted_score = 0U;
        g_jit_methods[i].snapshotted_osr   = 0U;
        g_jit_methods[i].entry_mono_mask   = 0U;
    }
}

static int
llvmir_cmp_hot_record(const void *a, const void *b)
{
    const LLVMIRHotMethodRecord *x = (const LLVMIRHotMethodRecord *)a;
    const LLVMIRHotMethodRecord *y = (const LLVMIRHotMethodRecord *)b;
    if (y->hot_score > x->hot_score) return 1;
    if (y->hot_score < x->hot_score) return -1;
    if (y->osr_count > x->osr_count) return 1;
    if (y->osr_count < x->osr_count) return -1;
    if (x->hash < y->hash) return -1;
    if (x->hash > y->hash) return 1;
    if (x->lit_hash < y->lit_hash) return -1;
    if (x->lit_hash > y->lit_hash) return 1;
    return 0;
}

static uint32_t
llvmir_p2_get_hot_methods(LLVMIRHotMethodRecord *out, uint32_t max_count, uint32_t min_score)
{
    if (!out || max_count == 0U) return 0U;
    llvmir_p2_telemetry_snapshot_all();

    uint32_t n = 0U;
    for (uint32_t i = 0U; i < LLVMIR_P2_TELEM_SIZE; i++) {
        const LLVMIRP2TelemEntry *e = &g_p2_telemetry[i];
        if (!e->used) continue;
        if (e->hot_score < (uint64_t)min_score) continue;
        if (llvmir_aot_has_key(e->header_oop, e->hash, e->bc_len, e->lit_hash)) continue;

        uint16_t num_sites = 0U, mono_sites = 0U, poly_sites = 0U;
        if (e->pic_epoch == g_aot_epoch) {
            num_sites = e->num_pic_sites;
            for (uint16_t p = 0U; p < num_sites; p++) {
                uint8_t st = e->pic_sites[p].state;
                if (st == LLVMIR_PIC_STATE_MONO_PURE
                    || st == LLVMIR_PIC_STATE_MONO_QUICK
                    || st == LLVMIR_PIC_STATE_MONO_CPRIM) {
                    mono_sites++;
                } else if (st == LLVMIR_PIC_STATE_POLY) {
                    poly_sites++;
                }
            }
        }

        LLVMIRHotMethodRecord *rec = &g_p2_hot_scratch[n++];
        rec->header_oop     = e->header_oop;
        rec->hash           = e->hash;
        rec->bc_len         = e->bc_len;
        rec->osr_count      = e->osr_count;
        rec->hot_score      = e->hot_score;
        rec->num_pic_sites  = num_sites;
        rec->mono_pic_sites = mono_sites;
        rec->poly_pic_sites = poly_sites;
        rec->pad            = 0U;
        rec->lit_hash       = e->lit_hash;
    }

    if (n > 1U) {
        qsort(g_p2_hot_scratch, n, sizeof(LLVMIRHotMethodRecord), llvmir_cmp_hot_record);
    }
    uint32_t copy_n = (n < max_count) ? n : max_count;
    if (copy_n > 0U) {
        memcpy(out, g_p2_hot_scratch, (size_t)copy_n * sizeof(LLVMIRHotMethodRecord));
    }
    return copy_n;
}

static LLVMIRJitMethod *llvmir_jit_find_method(Oop m);

static uint32_t
llvmir_p2_get_pic_profile_v4(uintptr_t method_oop, LLVMIRPicSiteProfileV4 *out,
                             uint32_t max_sites, uint64_t *out_epoch)
{
    if (out_epoch) *out_epoch = g_aot_epoch;
    if (!out || max_sites == 0U || method_oop == 0U) return 0U;

    LLVMIRAotMethodKey key;
    if (!llvmir_aot_compute_key_impl(method_oop, &key)) {
        return 0U;
    }

    LLVMIRJitMethod *jm = llvmir_jit_find_method((Oop)method_oop);
    if (jm && jm->valid) {
        llvmir_p2_telemetry_snapshot_method(jm);
    }

    const LLVMIRP2TelemEntry *e = llvmir_p2_telemetry_find(
        key.header_oop, key.hash, key.bc_len, key.lit_hash, 0, 0ULL);
    uint32_t copy_n = 0U;
    if (e && e->pic_epoch == g_aot_epoch) {
        copy_n = e->num_pic_sites;
        if (copy_n > max_sites) copy_n = max_sites;
        if (copy_n > 0U) {
            memcpy(out, e->pic_sites, (size_t)copy_n * sizeof(LLVMIRPicSiteProfileV4));
        }
        if (jm && jm->valid && jm->pic_meta && jm->pic_epoch == g_aot_epoch
            && jm->num_pics > LLVMIR_P2_TELEM_MAX_PICS && max_sites > LLVMIR_P2_TELEM_MAX_PICS) {
            uint32_t total = jm->num_pics;
            if (total > max_sites) total = max_sites;
            for (uint32_t p = LLVMIR_P2_TELEM_MAX_PICS; p < total; p++) {
                llvmir_p2_telemetry_copy_meta_to_profile_v4(&out[p], &jm->pic_meta[p]);
            }
            copy_n = total;
        }
    } else if (jm && jm->valid && jm->pic_meta && jm->pic_epoch == g_aot_epoch && jm->num_pics > 0U) {
        copy_n = jm->num_pics;
        if (copy_n > max_sites) copy_n = max_sites;
        for (uint32_t p = 0U; p < copy_n; p++) {
            llvmir_p2_telemetry_copy_meta_to_profile_v4(&out[p], &jm->pic_meta[p]);
        }
    }
    if (copy_n < max_sites) {
        if (e && e->entry_epoch == g_aot_epoch && (e->entry_mono_mask & 31U) != 0U) {
            llvmir_p2_fill_entry_profile_v4(&out[copy_n++], e->entry_nargs, e->entry_mono_mask,
                                            e->entry_rcvr_ci, e->entry_arg_ci);
        } else if (jm && jm->valid && jm->entry_epoch == g_aot_epoch && (jm->entry_mono_mask & 31U) != 0U) {
            llvmir_p2_fill_entry_profile_v4(&out[copy_n++], jm->entry_nargs, jm->entry_mono_mask,
                                            jm->entry_rcvr_ci, jm->entry_arg_ci);
        }
    }
    if (copy_n > 0U) return copy_n;

    return 0U;
}

static uint32_t
llvmir_p2_get_pic_profile(uintptr_t method_oop, LLVMIRPicSiteProfile *out,
                          uint32_t max_sites, uint64_t *out_epoch)
{
    if (out_epoch) *out_epoch = g_aot_epoch;
    if (!out || max_sites == 0U || method_oop == 0U) return 0U;

    LLVMIRAotMethodKey key;
    if (!llvmir_aot_compute_key_impl(method_oop, &key)) {
        return 0U;
    }

    LLVMIRJitMethod *jm = llvmir_jit_find_method((Oop)method_oop);
    if (jm && jm->valid) {
        llvmir_p2_telemetry_snapshot_method(jm);
    }

    const LLVMIRP2TelemEntry *e = llvmir_p2_telemetry_find(
        key.header_oop, key.hash, key.bc_len, key.lit_hash, 0, 0ULL);
    if (e && e->pic_epoch == g_aot_epoch) {
        uint32_t copy_n = e->num_pic_sites;
        if (copy_n > max_sites) copy_n = max_sites;
        for (uint32_t p = 0U; p < copy_n; p++) {
            memcpy(&out[p], &e->pic_sites[p], sizeof(LLVMIRPicSiteProfile));
        }
        if (jm && jm->valid && jm->pic_meta && jm->pic_epoch == g_aot_epoch
            && jm->num_pics > LLVMIR_P2_TELEM_MAX_PICS && max_sites > LLVMIR_P2_TELEM_MAX_PICS) {
            uint32_t total = jm->num_pics;
            if (total > max_sites) total = max_sites;
            for (uint32_t p = LLVMIR_P2_TELEM_MAX_PICS; p < total; p++) {
                llvmir_p2_telemetry_copy_meta_to_profile(&out[p], &jm->pic_meta[p]);
            }
            copy_n = total;
        }
        return copy_n;
    }

    if (jm && jm->valid && jm->pic_meta && jm->pic_epoch == g_aot_epoch && jm->num_pics > 0U) {
        uint32_t copy_n = jm->num_pics;
        if (copy_n > max_sites) copy_n = max_sites;
        for (uint32_t p = 0U; p < copy_n; p++) {
            llvmir_p2_telemetry_copy_meta_to_profile(&out[p], &jm->pic_meta[p]);
        }
        return copy_n;
    }

    return 0U;
}

static void
llvmir_jit_pic_meta_reset_site(LLVMIRJitPicMeta *pm)
{
    if (!pm) return;
    pm->flags            &= LLVMIR_PIC_FLAG_IS_SUPER;
    pm->state             = LLVMIR_PIC_STATE_EMPTY;
    pm->rcvr_class_idx    = 0U;
    pm->arg0_class_idx    = 0U;
    pm->arg1_class_idx    = 0U;
    pm->callee_header_oop = 0ULL;
    pm->callee_hash       = 0ULL;
    pm->callee_bc_len     = 0U;
    pm->callee_prim_idx   = 0U;
    pm->callee_lit_hash   = 0ULL;
}

static uint32_t llvmir_extract_prim_index(Oop callee_m, sqIntptr_t pf);

static void
llvmir_jit_pic_meta_mark_poly(LLVMIRJitPicMeta *pm)
{
    pm->state             = LLVMIR_PIC_STATE_POLY;
    pm->rcvr_class_idx    = 0U;
    pm->arg0_class_idx    = 0U;
    pm->arg1_class_idx    = 0U;
    pm->flags            &= ~(LLVMIR_PIC_FLAG_ARG0_MONO | LLVMIR_PIC_FLAG_ARG1_MONO);
    pm->callee_header_oop = 0ULL;
    pm->callee_hash       = 0ULL;
    pm->callee_bc_len     = 0U;
    pm->callee_prim_idx   = 0U;
    pm->callee_lit_hash   = 0ULL;
}

static void
llvmir_jit_pic_meta_record_ex(LLVMIRJitMethod *caller_jm, LLVMIRJitPicMeta *pm,
                              uint32_t rtag, uint64_t packed_arg_tags, uint8_t new_state,
                              Oop callee_m, sqIntptr_t pf, uint8_t evicted, uint32_t extra_flags)
{
    if (!caller_jm || !pm || rtag == 0U || rtag == SPUR_FWD_PUN) return;
    if (caller_jm->pic_epoch != g_aot_epoch) {
        for (uint16_t i = 0U; i < caller_jm->num_pics; i++) {
            llvmir_jit_pic_meta_reset_site(&caller_jm->pic_meta[i]);
        }
        caller_jm->pic_epoch = g_aot_epoch;
    }
    if (evicted) {
        pm->flags |= LLVMIR_PIC_FLAG_OVERFLOWED;
    }
    pm->flags |= (extra_flags & (LLVMIR_PIC_FLAG_GENERIC | LLVMIR_PIC_FLAG_PREDICATED));
    /* V4 PIC profiles track only (rcvr, arg0, arg1); generic sends with nargs > 2
     * have unobserved dispatched positions 3+, so force POLY to prevent unsound caller inlining. */
    if ((pm->flags & LLVMIR_PIC_FLAG_OVERFLOWED) != 0U
        || pm->state == LLVMIR_PIC_STATE_POLY
        || ((pm->flags & LLVMIR_PIC_FLAG_GENERIC) != 0U && pm->nargs > 2U)) {
        llvmir_jit_pic_meta_mark_poly(pm);
        return;
    }

    uint32_t a0 = (pm->nargs >= 1U) ? (uint32_t)(packed_arg_tags & 0xFFFFFFFFULL) : 0U;
    uint32_t a1 = (pm->nargs >= 2U) ? (uint32_t)(packed_arg_tags >> 32) : 0U;
    if (a0 == SPUR_FWD_PUN) a0 = 0U;
    if (a1 == SPUR_FWD_PUN) a1 = 0U;

    if (pm->state != LLVMIR_PIC_STATE_EMPTY) {
        if (pm->rcvr_class_idx != rtag) {
            llvmir_jit_pic_meta_mark_poly(pm);
            return;
        }
        if ((pm->flags & LLVMIR_PIC_FLAG_ARG0_MONO) != 0U && (a0 == 0U || pm->arg0_class_idx != a0)) {
            pm->arg0_class_idx = 0U;
            pm->flags &= ~LLVMIR_PIC_FLAG_ARG0_MONO;
        }
        if ((pm->flags & LLVMIR_PIC_FLAG_ARG1_MONO) != 0U && (a1 == 0U || pm->arg1_class_idx != a1)) {
            pm->arg1_class_idx = 0U;
            pm->flags &= ~LLVMIR_PIC_FLAG_ARG1_MONO;
        }
        if ((pm->flags & LLVMIR_PIC_FLAG_GENERIC) != 0U) {
            if ((pm->nargs >= 1U && (pm->flags & LLVMIR_PIC_FLAG_ARG0_MONO) == 0U)
                || (pm->nargs >= 2U && (pm->flags & LLVMIR_PIC_FLAG_ARG1_MONO) == 0U)) {
                llvmir_jit_pic_meta_mark_poly(pm);
                return;
            }
            if (callee_m != 0) {
                uint64_t chd2 = 0ULL, chash2 = 0ULL, clit2 = 0ULL;
                uint32_t cbclen2 = 0U;
                (void)llvmir_aot_compute_any_method_key((uintptr_t)callee_m, &chd2, &chash2, &cbclen2, &clit2);
                if (chash2 != pm->callee_hash || chd2 != pm->callee_header_oop || clit2 != pm->callee_lit_hash) {
                    llvmir_jit_pic_meta_mark_poly(pm);
                    return;
                }
            }
            return;
        }
        if (callee_m == 0) return;
        uint64_t chd2 = 0ULL, chash2 = 0ULL, clit2 = 0ULL;
        uint32_t cbclen2 = 0U;
        (void)llvmir_aot_compute_any_method_key((uintptr_t)callee_m, &chd2, &chash2, &cbclen2, &clit2);
        uint32_t cprim2 = 0U;
        if (new_state == LLVMIR_PIC_STATE_MONO_QUICK) {
            cprim2 = (uint32_t)pf;
        } else if (new_state == LLVMIR_PIC_STATE_MONO_CPRIM) {
            cprim2 = llvmir_extract_prim_index(callee_m, pf);
        }
        pm->state             = new_state;
        pm->callee_header_oop = chd2;
        pm->callee_hash       = chash2;
        pm->callee_bc_len     = cbclen2;
        pm->callee_prim_idx   = cprim2;
        pm->callee_lit_hash   = clit2;
        return;
    }

    if (callee_m == 0) return;
    uint64_t chd = 0ULL, chash = 0ULL, clithash = 0ULL;
    uint32_t cbclen = 0U;
    (void)llvmir_aot_compute_any_method_key((uintptr_t)callee_m, &chd, &chash, &cbclen, &clithash);
    uint32_t cprim = 0U;
    if (new_state == LLVMIR_PIC_STATE_MONO_QUICK) {
        cprim = (uint32_t)pf;
    } else if (new_state == LLVMIR_PIC_STATE_MONO_CPRIM) {
        cprim = llvmir_extract_prim_index(callee_m, pf);
    }
    pm->state             = new_state;
    pm->rcvr_class_idx    = rtag;
    pm->arg0_class_idx    = a0;
    pm->arg1_class_idx    = a1;
    if (a0 != 0U) pm->flags |= LLVMIR_PIC_FLAG_ARG0_MONO;
    if (a1 != 0U) pm->flags |= LLVMIR_PIC_FLAG_ARG1_MONO;
    pm->callee_header_oop = chd;
    pm->callee_hash       = chash;
    pm->callee_bc_len     = cbclen;
    pm->callee_prim_idx   = cprim;
    pm->callee_lit_hash   = clithash;
}

static void
llvmir_jit_pic_meta_record(LLVMIRJitMethod *caller_jm, LLVMIRJitPicMeta *pm,
                           uint32_t rtag, uint64_t packed_arg_tags, uint8_t new_state,
                           Oop callee_m, sqIntptr_t pf, uint8_t evicted)
{
    llvmir_jit_pic_meta_record_ex(caller_jm, pm, rtag, packed_arg_tags, new_state,
                                  callee_m, pf, evicted, 0U);
}
#endif /* LLVM_IR_AOT */

/* Compile latency & runtime counters (printed only if LLVMIR_JIT_STATS=1) */
#define LLVMIR_JIT_LAT_SAMPLES 4096U
static uint64_t g_jit_stat_compiles = 0;
static uint64_t g_jit_stat_declined = 0;
static uint64_t g_jit_stat_compile_ns = 0;
static uint64_t g_jit_stat_compile_ns_max = 0;
static uint64_t g_jit_stat_code_bytes = 0;
static uint64_t g_jit_stat_hot_bytes = 0;
static uint64_t g_jit_stat_cold_bytes = 0;
static uint64_t g_jit_stat_flushes = 0;
static uint64_t g_jit_method_inval_gen = 0;
static uint64_t g_jit_stat_scav_scans = 0;
static uint64_t g_jit_stat_pic_misses = 0;
static uint64_t g_jit_stat_osr_entries = 0;
static uint64_t g_jit_stat_hint_eager = 0;
static uint64_t g_jit_stat_hint_no_osr = 0;
#ifdef LLVM_IR_AOT
static uint8_t  g_jit_aot_pin_mode = 0U; /* 0=auto (flags & 8), 1=m6 (flags & 2), 2=none */
static uint8_t  g_jit_aot_pin_parsed = 0U;
static uint64_t g_jit_stat_aot_pin_declines = 0;

static inline uint8_t
llvmir_jit_get_aot_pin_mode(void)
{
    if (__builtin_expect(!g_jit_aot_pin_parsed, 0)) {
        g_jit_aot_pin_parsed = 1U;
        const char *pin = getenv("LLVMIR_AOT_PIN");
        if (pin && pin[0] != '\0') {
            if (strcmp(pin, "auto") == 0) {
                g_jit_aot_pin_mode = 0U;
            } else if (strcmp(pin, "m6") == 0) {
                g_jit_aot_pin_mode = 1U;
            } else if (strcmp(pin, "none") == 0) {
                g_jit_aot_pin_mode = 2U;
            } else {
                fprintf(stderr,
                    "[LLVM-IR Pass 2 JIT] WARNING: unrecognized LLVMIR_AOT_PIN='%s' (expected auto|m6|none); defaulting to auto\n",
                    pin);
                g_jit_aot_pin_mode = 0U;
            }
        }
    }
    return g_jit_aot_pin_mode;
}
#endif
static uint32_t g_jit_lat_samples[LLVMIR_JIT_LAT_SAMPLES];
static uint32_t g_jit_lat_count = 0;

/* Detailed opt-in profiler (active ONLY when LLVMIR_JIT_STATS=2; zero overhead otherwise) */
enum {
    LLVMIR_PCAT_PURE_FILL = 0,
    LLVMIR_PCAT_PURE_POLY,
    LLVMIR_PCAT_QUICK_LE295,
    LLVMIR_PCAT_QUICK_GT295,
    LLVMIR_PCAT_C_PRIM,
    LLVMIR_PCAT_MC_MISS,
    LLVMIR_PCAT_COUNT
};
static uint64_t g_jit_prof_pic_cat[LLVMIR_PCAT_COUNT];
static uint64_t g_jit_prof_pfb_idx[600];
static uint64_t g_jit_prof_pfb_total = 0;
static uint64_t g_jit_prof_mega_fill_total = 0;
static uint64_t g_jit_prof_mega_fill_by_na[4];

typedef struct {
    char       sel[48];
    uint32_t   prim_idx;
    uint32_t   nargs;
    sqIntptr_t pf;
    uint64_t   pic_hits;
    uint64_t   call_hits;
} LLVMIRProfPrimEntry;

#define LLVMIR_PROF_MAX_PRIMS 512U
static LLVMIRProfPrimEntry g_jit_prof_prims[LLVMIR_PROF_MAX_PRIMS];
static uint32_t            g_jit_prof_prim_cnt = 0;

typedef struct {
    const char *reason;
    uint32_t    op;
    uint64_t    count;
} LLVMIRProfDeclineEntry;

#define LLVMIR_PROF_MAX_DECLINES 64U
static LLVMIRProfDeclineEntry g_jit_prof_declines[LLVMIR_PROF_MAX_DECLINES];
static uint32_t               g_jit_prof_decline_cnt = 0;

static void
llvmir_copy_symbol_name(Oop sel, char *dst, size_t cap)
{
    if (!OOP_IS_PTR(sel)) {
        snprintf(dst, cap, "<imm:%lld>", (long long)sel);
        return;
    }
    uint32_t h = *(uint32_t *)(uintptr_t)sel;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 16U || fmt > 23U) {
        snprintf(dst, cap, "<fmt:%u>", fmt);
        return;
    }
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)sel + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)sel - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t blen = ns * 8ULL - (uint64_t)(fmt & 7U);
    if (blen >= cap) blen = cap - 1U;
    memcpy(dst, (const char *)(uintptr_t)sel + 8, (size_t)blen);
    dst[blen] = '\0';
}

static uint32_t
llvmir_extract_prim_index(Oop callee_m, sqIntptr_t pf)
{
    if (pf > 0 && pf <= MaxQuickPrimitiveIndex) return (uint32_t)pf;
    if (!OOP_IS_PTR(callee_m)) return 0U;
    /* A method dictionary may hold any object (it gets #run:with:in:, primitiveInvokeObjectAsMethod).
     * Such an object has no method header: its fields must not be read as one. */
    if ((((*(uint32_t *)(uintptr_t)callee_m) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) < SPUR_FMT_FIRST_METHOD) return 0U;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)callee_m + 8);
    if (!(hd & SPUR_METHOD_HAS_PRIM_FLAG)) return 0U;
    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    const uint8_t *bc = (const uint8_t *)(uintptr_t)callee_m + bc_start;
    if (bc[0] == 248U) {
        return (uint32_t)bc[1] | ((uint32_t)bc[2] << 8);
    }
    return 0U;
}

static void
llvmir_jit_prof_record_pic_cat(int cat)
{
    if (cat >= 0 && cat < LLVMIR_PCAT_COUNT) g_jit_prof_pic_cat[cat]++;
}

static void
llvmir_jit_prof_record_prim(Oop sel, Oop callee_m, sqIntptr_t pf, uint32_t nargs, int from_pic)
{
    char sbuf[48];
    llvmir_copy_symbol_name(sel, sbuf, sizeof(sbuf));
    uint32_t pidx = llvmir_extract_prim_index(callee_m, pf);
    for (uint32_t i = 0; i < g_jit_prof_prim_cnt; i++) {
        if (g_jit_prof_prims[i].pf == pf
            && g_jit_prof_prims[i].prim_idx == pidx
            && g_jit_prof_prims[i].nargs == nargs
            && strcmp(g_jit_prof_prims[i].sel, sbuf) == 0) {
            if (from_pic) g_jit_prof_prims[i].pic_hits++;
            else          g_jit_prof_prims[i].call_hits++;
            return;
        }
    }
    if (g_jit_prof_prim_cnt < LLVMIR_PROF_MAX_PRIMS) {
        LLVMIRProfPrimEntry *e = &g_jit_prof_prims[g_jit_prof_prim_cnt++];
        memcpy(e->sel, sbuf, sizeof(e->sel));
        e->prim_idx  = pidx;
        e->nargs     = nargs;
        e->pf        = pf;
        e->pic_hits  = from_pic ? 1ULL : 0ULL;
        e->call_hits = from_pic ? 0ULL : 1ULL;
    }
}

static void
llvmir_jit_prof_record_decline(const char *reason, uint32_t op)
{
    if (!g_jit_prof_enabled) return;
    for (uint32_t i = 0; i < g_jit_prof_decline_cnt; i++) {
        if (g_jit_prof_declines[i].op == op && strcmp(g_jit_prof_declines[i].reason, reason) == 0) {
            g_jit_prof_declines[i].count++;
            return;
        }
    }
    if (g_jit_prof_decline_cnt < LLVMIR_PROF_MAX_DECLINES) {
        g_jit_prof_declines[g_jit_prof_decline_cnt].reason = reason;
        g_jit_prof_declines[g_jit_prof_decline_cnt].op     = op;
        g_jit_prof_declines[g_jit_prof_decline_cnt].count  = 1ULL;
        g_jit_prof_decline_cnt++;
    }
}

static int
llvmir_cmp_prof_prim(const void *a, const void *b)
{
    const LLVMIRProfPrimEntry *x = (const LLVMIRProfPrimEntry *)a;
    const LLVMIRProfPrimEntry *y = (const LLVMIRProfPrimEntry *)b;
    uint64_t tx = x->pic_hits + x->call_hits;
    uint64_t ty = y->pic_hits + y->call_hits;
    if (ty > tx) return 1;
    if (ty < tx) return -1;
    return 0;
}

static int
llvmir_cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void
llvmir_jit_perf_map_close(void)
{
    if (g_jit_perf_map_file) {
        fclose(g_jit_perf_map_file);
        g_jit_perf_map_file = NULL;
        g_jit_perf_map_pid = 0;
    }
}

static void
llvmir_perf_sanitize(char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20U || c == 0x7FU || c == '\n' || c == '\r' || c == '\t') {
            *s = '_';
        }
    }
}

static int
llvmir_copy_spur_bytes_safe(Oop sym, char *dst, size_t cap)
{
    if (!OOP_IS_PTR(sym) || cap < 2U) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)sym;
    if ((h & 0x3FFFF7U) == 0U) return 0; /* forwarder or free */
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 16U || fmt > 23U) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)sym + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)sym - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t blen = ns * 8ULL - (uint64_t)(fmt & 7U);
    if (blen == 0ULL) return 0;
    if (blen >= cap) blen = cap - 1U;
    memcpy(dst, (const char *)(uintptr_t)sym + 8, (size_t)blen);
    dst[blen] = '\0';
    llvmir_perf_sanitize(dst);
    return 1;
}

static void
llvmir_jit_perf_map_write_method(Oop m, int is_block, const void *alloc_base, uint32_t code_size)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (__builtin_expect(!g_jit_perf_map_enabled, 1)) return;
    if (!alloc_base || code_size == 0U) return;

    pid_t pid = getpid();
    if (!g_jit_perf_map_file || g_jit_perf_map_pid != pid) {
        if (g_jit_perf_map_file) {
            fclose(g_jit_perf_map_file);
            g_jit_perf_map_file = NULL;
        }
        char path[64];
        snprintf(path, sizeof(path), "/tmp/perf-%lld.map", (long long)pid);
        g_jit_perf_map_file = fopen(path, "a");
        if (!g_jit_perf_map_file) return;
        g_jit_perf_map_pid = pid;
    }

    /* Walk outerCode literals (up to 8 levels) if this is a CompiledBlock */
    Oop home_m = m;
    if (is_block) {
        for (int depth = 0; depth < 8; depth++) {
            if (!OOP_IS_PTR(home_m)) break;
            uint32_t h = *(uint32_t *)(uintptr_t)home_m;
            if ((h & 0x3FFFF7U) == 0U) break;
            uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
            if (fmt < SPUR_FMT_FIRST_METHOD) break;
            uint64_t hd = *(uint64_t *)((char *)(uintptr_t)home_m + 8);
            uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
            if (nlits == 0U) break;
            Oop last_lit = *(Oop *)((char *)(uintptr_t)home_m + 16U + (size_t)(nlits - 1U) * 8U);
            if (!OOP_IS_PTR(last_lit)) break;
            uint32_t lh = *(uint32_t *)(uintptr_t)last_lit;
            if ((lh & 0x3FFFF7U) == 0U) break;
            uint32_t lfmt = (lh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
            if (lfmt < SPUR_FMT_FIRST_METHOD) break;
            home_m = last_lit;
        }
    }

    char cls_buf[96] = "";
    char sel_buf[96] = "";
    int have_cls = 0, have_sel = 0;

    if (OOP_IS_PTR(home_m)) {
        uint32_t hh = *(uint32_t *)(uintptr_t)home_m;
        uint32_t hfmt = (hh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if ((hh & 0x3FFFF7U) != 0U && hfmt >= SPUR_FMT_FIRST_METHOD) {
            uint64_t hhd = *(uint64_t *)((char *)(uintptr_t)home_m + 8);
            uint32_t nlits = (uint32_t)((hhd >> 3) & SPUR_METHOD_NUMLITS_MASK);
            if (nlits >= 2U) {
                /* Selector via VM's maybeSelectorOfMethod (handles ByteSymbol & AdditionalMethodState) */
                Oop sel_oop = (Oop)maybeSelectorOfMethod((sqInt)home_m);
                if (sel_oop != 0 && sel_oop != (Oop)GIV(nilObj)) {
                    have_sel = llvmir_copy_spur_bytes_safe(sel_oop, sel_buf, sizeof(sel_buf));
                }
                /* Class via VM's safeMethodClassOf (follows forwarders) + classNameIndex/thisClassIndex */
                Oop cls_oop = (Oop)safeMethodClassOf((sqInt)home_m);
                if (OOP_IS_PTR(cls_oop) && cls_oop != (Oop)GIV(nilObj)) {
                    uint32_t ch = *(uint32_t *)(uintptr_t)cls_oop;
                    uint32_t cfmt = (ch >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
                    if ((ch & 0x3FFFF7U) != 0U && cfmt <= 5U) {
                        uint64_t cns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)cls_oop + 7);
                        if (cns == 255ULL) {
                            cns = (*(uint64_t *)((char *)(uintptr_t)cls_oop - 8)) & 0x00FFFFFFFFFFFFFFULL;
                        }
                        int is_meta = 0;
                        if (cns == (uint64_t)GIV(metaclassNumSlots) && (uint64_t)GIV(thisClassIndex) < cns) {
                            Oop tc = *(Oop *)((char *)(uintptr_t)cls_oop + 8U + (size_t)GIV(thisClassIndex) * 8U);
                            if (OOP_IS_PTR(tc) && tc != (Oop)GIV(nilObj)) {
                                uint32_t th = *(uint32_t *)(uintptr_t)tc;
                                uint32_t tfmt = (th >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
                                if ((th & 0x3FFFF7U) != 0U && tfmt <= 5U) {
                                    cls_oop = tc;
                                    cns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)cls_oop + 7);
                                    if (cns == 255ULL) {
                                        cns = (*(uint64_t *)((char *)(uintptr_t)cls_oop - 8)) & 0x00FFFFFFFFFFFFFFULL;
                                    }
                                    is_meta = 1;
                                }
                            }
                        }
                        if ((uint64_t)GIV(classNameIndex) < cns) {
                            Oop name_oop = *(Oop *)((char *)(uintptr_t)cls_oop + 8U + (size_t)GIV(classNameIndex) * 8U);
                            if (llvmir_copy_spur_bytes_safe(name_oop, cls_buf, sizeof(cls_buf) - 8U)) {
                                if (is_meta) strcat(cls_buf, " class");
                                have_cls = 1;
                            }
                        }
                    }
                }
            }
        }
    }

    char label[256];
    if (have_cls && have_sel) {
        if (is_block) {
            snprintf(label, sizeof(label), "Pharo:%s>>#%s[block@0x%llx]",
                     cls_buf, sel_buf, (unsigned long long)m);
        } else {
            snprintf(label, sizeof(label), "Pharo:%s>>#%s", cls_buf, sel_buf);
        }
    } else if (have_sel) {
        snprintf(label, sizeof(label), "Pharo:?>>#%s@0x%llx", sel_buf, (unsigned long long)m);
    } else {
        snprintf(label, sizeof(label), "Pharo:%s@0x%llx",
                 is_block ? "CompiledBlock" : "CompiledMethod", (unsigned long long)m);
    }
    fprintf(g_jit_perf_map_file, "%llx %x %s [llvmir-jit g%llu]\n",
            (unsigned long long)(uintptr_t)alloc_base, (unsigned int)code_size,
            label, (unsigned long long)g_jit_stat_flushes);
    fflush(g_jit_perf_map_file);
}

/* =========================================================================
 * Pass 2 JIT Pragma Hints (<llvmJit: #eager>, <llvmJit: #never>, <llvmJitNoOSR>)
 * Zero-allocation Spur64 reader; >99% of methods exit on the penultimate
 * literal format check (ByteSymbol fmt >= 16 != AdditionalMethodState fmt 3).
 * ========================================================================= */
static inline Oop
llvmir_jit_follow_fwd(Oop o)
{
    for (int hop = 0; hop < 4 && OOP_IS_PTR(o); hop++) {
        uint32_t h = *(uint32_t *)(uintptr_t)o;
        if ((h & 0x3FFFFFU) != 8U) break;
        o = *(Oop *)((char *)(uintptr_t)o + 8);
    }
    return o;
}

static inline uint64_t
llvmir_jit_obj_nslots(Oop o)
{
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)o + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)o - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    return ns;
}

static inline int
llvmir_jit_bytes_eq(Oop o, const char *lit, size_t len)
{
    o = llvmir_jit_follow_fwd(o);
    if (!OOP_IS_PTR(o)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)o;
    uint32_t ci = h & 0x3FFFFFU;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (ci == 0U || ci == 8U || fmt < 16U || fmt > 23U) return 0;
    uint64_t nslots = llvmir_jit_obj_nslots(o);
    uint64_t nbytes = nslots * 8ULL - (uint64_t)(fmt & 7U);
    if (nbytes != (uint64_t)len) return 0;
    return memcmp((const char *)(uintptr_t)o + 8, lit, len) == 0;
}

static uint32_t
llvmir_jit_method_hints(Oop m)
{
    Oop home = llvmir_jit_follow_fwd(m);
    if (!OOP_IS_PTR(home)) return 0U;
    uint32_t hh = *(uint32_t *)(uintptr_t)home;
    uint32_t hci = hh & 0x3FFFFFU;
    uint32_t hfmt = (hh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (hci == 0U || hci == 8U || hfmt < SPUR_FMT_FIRST_METHOD) return 0U;

    /* Walk outerCode literals (up to 8 levels) if m is a CompiledBlock */
    for (int depth = 0; depth < 8; depth++) {
        uint64_t hd = *(uint64_t *)((char *)(uintptr_t)home + 8);
        uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
        if (nlits == 0U) return 0U;
        if ((uint64_t)nlits + 1ULL > llvmir_jit_obj_nslots(home)) return 0U;
        Oop last_lit = llvmir_jit_follow_fwd(*(Oop *)((char *)(uintptr_t)home + 16U + (size_t)(nlits - 1U) * 8U));
        if (!OOP_IS_PTR(last_lit)) break;
        uint32_t lh = *(uint32_t *)(uintptr_t)last_lit;
        uint32_t lci = lh & 0x3FFFFFU;
        uint32_t lfmt = (lh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (lci == 0U || lci == 8U || lfmt < SPUR_FMT_FIRST_METHOD) break;
        home = last_lit;
    }

    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)home + 8);
    uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if (nlits < 2U) return 0U;
    if ((uint64_t)nlits + 1ULL > llvmir_jit_obj_nslots(home)) return 0U;

    Oop penult = llvmir_jit_follow_fwd(*(Oop *)((char *)(uintptr_t)home + 16U + (size_t)(nlits - 2U) * 8U));
    if (!OOP_IS_PTR(penult)) return 0U;
    uint32_t ph = *(uint32_t *)(uintptr_t)penult;
    uint32_t pci = ph & 0x3FFFFFU;
    uint32_t pfmt = (ph >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (pci == 0U || pci == 8U || pfmt != 3U) return 0U;

    uint64_t pns = llvmir_jit_obj_nslots(penult);
    if (pns < 3ULL) return 0U;
    Oop ams_method = llvmir_jit_follow_fwd(*(Oop *)((char *)(uintptr_t)penult + 8U));
    if (ams_method != home) return 0U;

    uint32_t hints = 0U;
    uint64_t max_slots = pns > 66ULL ? 66ULL : pns;
    for (uint64_t i = 2ULL; i < max_slots; i++) {
        Oop item = llvmir_jit_follow_fwd(*(Oop *)((char *)(uintptr_t)penult + 8U + (size_t)i * 8U));
        if (!OOP_IS_PTR(item)) continue;
        uint32_t ih = *(uint32_t *)(uintptr_t)item;
        uint32_t ici = ih & 0x3FFFFFU;
        uint32_t ifmt = (ih >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (ici == 0U || ici == 8U || ifmt != 1U) continue;
        if (llvmir_jit_obj_nslots(item) != 4ULL) continue;
        Oop p_method = llvmir_jit_follow_fwd(*(Oop *)((char *)(uintptr_t)item + 8U + 3U * 8U));
        if (p_method != home) continue;

        Oop p_sel = *(Oop *)((char *)(uintptr_t)item + 8U);
        if (llvmir_jit_bytes_eq(p_sel, "llvmJitNoOSR", 12U)) {
            hints |= LLVMIR_JIT_HINT_NO_OSR;
            continue;
        }
        if (llvmir_jit_bytes_eq(p_sel, "llvmJit:", 8U)) {
            Oop p_args = llvmir_jit_follow_fwd(*(Oop *)((char *)(uintptr_t)item + 16U));
            if (!OOP_IS_PTR(p_args)) continue;
            uint32_t ah = *(uint32_t *)(uintptr_t)p_args;
            uint32_t aci = ah & 0x3FFFFFU;
            uint32_t afmt = (ah >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
            if (aci == 0U || aci == 8U || afmt != 2U) continue;
            if (llvmir_jit_obj_nslots(p_args) != 1ULL) continue;
            Oop arg0 = *(Oop *)((char *)(uintptr_t)p_args + 8U);
            if (llvmir_jit_bytes_eq(arg0, "eager", 5U)) {
                hints |= LLVMIR_JIT_HINT_EAGER;
            } else if (llvmir_jit_bytes_eq(arg0, "never", 5U)) {
                hints |= LLVMIR_JIT_HINT_NEVER;
            }
        }
    }
    return hints;
}

static uint32_t
llvmir_jit_initial_threshold(Oop m)
{
    uint32_t jh = llvmir_jit_method_hints(m);
    if ((jh & LLVMIR_JIT_HINT_NEVER) != 0U) return (uint32_t)-1;
    if ((jh & LLVMIR_JIT_HINT_EAGER) != 0U) return 1U;
    return (uint32_t)LLVMIR_JIT_THRESHOLD;
}

static void
llvmir_jit_print_stats(void)
{
    if (!g_jit_stat_compiles && !g_jit_stat_declined && !g_jit_stat_hint_never && !g_jit_stat_hint_no_osr
#ifdef LLVM_IR_AOT
        && !g_jit_stat_aot_pin_declines
#endif
    ) return;
    double mean_us = g_jit_stat_compiles
        ? ((double)g_jit_stat_compile_ns / 1000.0) / (double)g_jit_stat_compiles
        : 0.0;
    double med_us = 0.0, p95_us = 0.0;
    if (g_jit_lat_count > 0) {
        qsort(g_jit_lat_samples, g_jit_lat_count, sizeof(uint32_t), llvmir_cmp_u32);
        med_us = (double)g_jit_lat_samples[g_jit_lat_count / 2] / 1000.0;
        p95_us = (double)g_jit_lat_samples[(g_jit_lat_count * 95) / 100] / 1000.0;
    }
#ifdef LLVM_IR_AOT
    fprintf(stderr,
        "[LLVM-IR Pass 2 JIT] compiled=%llu declined=%llu code_bytes=%llu (hot=%llu cold=%llu) "
        "latency(us): mean=%.2f median=%.2f p95=%.2f max=%.2f "
        "pic_misses=%llu osr=%llu flushes=%llu scav_scans=%llu "
        "hints(eager=%llu never=%llu no_osr=%llu) aot_pin_declines=%llu\n",
        (unsigned long long)g_jit_stat_compiles,
        (unsigned long long)g_jit_stat_declined,
        (unsigned long long)g_jit_stat_code_bytes,
        (unsigned long long)g_jit_stat_hot_bytes,
        (unsigned long long)g_jit_stat_cold_bytes,
        mean_us, med_us, p95_us, (double)g_jit_stat_compile_ns_max / 1000.0,
        (unsigned long long)g_jit_stat_pic_misses,
        (unsigned long long)g_jit_stat_osr_entries,
        (unsigned long long)g_jit_stat_flushes,
        (unsigned long long)g_jit_stat_scav_scans,
        (unsigned long long)g_jit_stat_hint_eager,
        (unsigned long long)g_jit_stat_hint_never,
        (unsigned long long)g_jit_stat_hint_no_osr,
        (unsigned long long)g_jit_stat_aot_pin_declines);
#else
    fprintf(stderr,
        "[LLVM-IR Pass 2 JIT] compiled=%llu declined=%llu code_bytes=%llu (hot=%llu cold=%llu) "
        "latency(us): mean=%.2f median=%.2f p95=%.2f max=%.2f "
        "pic_misses=%llu osr=%llu flushes=%llu scav_scans=%llu "
        "hints(eager=%llu never=%llu no_osr=%llu)\n",
        (unsigned long long)g_jit_stat_compiles,
        (unsigned long long)g_jit_stat_declined,
        (unsigned long long)g_jit_stat_code_bytes,
        (unsigned long long)g_jit_stat_hot_bytes,
        (unsigned long long)g_jit_stat_cold_bytes,
        mean_us, med_us, p95_us, (double)g_jit_stat_compile_ns_max / 1000.0,
        (unsigned long long)g_jit_stat_pic_misses,
        (unsigned long long)g_jit_stat_osr_entries,
        (unsigned long long)g_jit_stat_flushes,
        (unsigned long long)g_jit_stat_scav_scans,
        (unsigned long long)g_jit_stat_hint_eager,
        (unsigned long long)g_jit_stat_hint_never,
        (unsigned long long)g_jit_stat_hint_no_osr);
#endif
    if (!g_jit_prof_enabled) return;
    fprintf(stderr,
        "  [PROF] pic_miss breakdown: pure_fill=%llu pure_poly=%llu quick<=295=%llu quick>295=%llu c_prim=%llu mc_miss=%llu\n",
        (unsigned long long)g_jit_prof_pic_cat[LLVMIR_PCAT_PURE_FILL],
        (unsigned long long)g_jit_prof_pic_cat[LLVMIR_PCAT_PURE_POLY],
        (unsigned long long)g_jit_prof_pic_cat[LLVMIR_PCAT_QUICK_LE295],
        (unsigned long long)g_jit_prof_pic_cat[LLVMIR_PCAT_QUICK_GT295],
        (unsigned long long)g_jit_prof_pic_cat[LLVMIR_PCAT_C_PRIM],
        (unsigned long long)g_jit_prof_pic_cat[LLVMIR_PCAT_MC_MISS]);
    fprintf(stderr,
        "  [PROF] rt_calls: send_miss=%llu exec_method=%llu call_prim=%llu (quick=%llu) return_miss=%llu (no_jm=%llu no_pc=%llu healed=%llu)\n",
        (unsigned long long)g_jit_prof_send_miss,
        (unsigned long long)g_jit_prof_exec_method,
        (unsigned long long)g_jit_prof_call_prim,
        (unsigned long long)g_jit_prof_call_prim_quick,
        (unsigned long long)g_jit_prof_return_miss,
        (unsigned long long)g_jit_prof_rm_no_jm,
        (unsigned long long)g_jit_prof_rm_no_pc,
        (unsigned long long)g_jit_prof_rm_healed);
    if (g_jit_prof_prim_cnt > 0) {
        qsort(g_jit_prof_prims, g_jit_prof_prim_cnt, sizeof(LLVMIRProfPrimEntry), llvmir_cmp_prof_prim);
        fprintf(stderr, "  [PROF] Top 25 (selector, primIdx, nargs) hitting pic_miss / call_prim:\n");
        uint32_t lim = g_jit_prof_prim_cnt < 25U ? g_jit_prof_prim_cnt : 25U;
        for (uint32_t i = 0; i < lim; i++) {
            const LLVMIRProfPrimEntry *e = &g_jit_prof_prims[i];
            fprintf(stderr, "    %2u. %-28s prim=%-4u nargs=%u pic=%-9llu call=%-9llu pf=%p\n",
                i + 1U, e->sel, e->prim_idx, e->nargs,
                (unsigned long long)e->pic_hits, (unsigned long long)e->call_hits, (void *)(uintptr_t)e->pf);
        }
    }
    {
        uint64_t tot_gen = 0, tot_arith = 0;
        for (int i = 0; i < 256; i++) { tot_gen += g_jit_prof_generic_op[i]; tot_arith += g_jit_prof_arith_op[i]; }
        if (tot_gen > 0) {
            fprintf(stderr, "  [PROF] rt_generic total=%llu top opcodes:", (unsigned long long)tot_gen);
            for (int k = 0; k < 10; k++) {
                int best = -1; uint64_t bv = 0;
                for (int i = 0; i < 256; i++) {
                    if (g_jit_prof_generic_op[i] > bv) { bv = g_jit_prof_generic_op[i]; best = i; }
                }
                if (best < 0 || bv == 0) break;
                fprintf(stderr, " op%d=%llu", best, (unsigned long long)bv);
                g_jit_prof_generic_op[best] = 0;
            }
            fprintf(stderr, "\n");
        }
        if (tot_arith > 0) {
            fprintf(stderr, "  [PROF] rt_arith_mixed total=%llu ops:", (unsigned long long)tot_arith);
            for (int i = 0; i < 256; i++) {
                if (g_jit_prof_arith_op[i]) fprintf(stderr, " op%d=%llu", i, (unsigned long long)g_jit_prof_arith_op[i]);
            }
            fprintf(stderr, " | tags(r,a):");
            for (int i = 0; i < 64; i++) {
                if (g_jit_prof_arith_tags[i]) fprintf(stderr, " (%d,%d)=%llu", i >> 3, i & 7, (unsigned long long)g_jit_prof_arith_tags[i]);
            }
            fprintf(stderr, "\n");
        }
        if (g_jit_prof_decline_cnt > 0) {
            fprintf(stderr, "  [PROF] declined reasons:");
            for (uint32_t i = 0; i < g_jit_prof_decline_cnt; i++) {
                fprintf(stderr, " %s(op=%u)=%llu",
                    g_jit_prof_declines[i].reason, g_jit_prof_declines[i].op,
                    (unsigned long long)g_jit_prof_declines[i].count);
            }
            fprintf(stderr, "\n");
        }
        if (g_jit_prof_pfb_total > 0) {
            uint64_t pfb_copy[600];
            memcpy(pfb_copy, g_jit_prof_pfb_idx, sizeof(pfb_copy));
            fprintf(stderr, "  [PROF] prim_fallback total=%llu top prims:", (unsigned long long)g_jit_prof_pfb_total);
            for (int k = 0; k < 15; k++) {
                int best = -1; uint64_t bv = 0;
                for (int i = 0; i < 600; i++) {
                    if (pfb_copy[i] > bv) { bv = pfb_copy[i]; best = i; }
                }
                if (best < 0 || bv == 0) break;
                fprintf(stderr, " p%d=%llu", best, (unsigned long long)bv);
                pfb_copy[best] = 0;
            }
            fprintf(stderr, "\n");
        }
        if (g_jit_prof_mega_fill_total > 0) {
            fprintf(stderr, "  [PROF] mega_fill total=%llu (na0=%llu na1=%llu na2=%llu na3=%llu)\n",
                (unsigned long long)g_jit_prof_mega_fill_total,
                (unsigned long long)g_jit_prof_mega_fill_by_na[0],
                (unsigned long long)g_jit_prof_mega_fill_by_na[1],
                (unsigned long long)g_jit_prof_mega_fill_by_na[2],
                (unsigned long long)g_jit_prof_mega_fill_by_na[3]);
        }
    }
}

static int g_jit_arena_disabled = 0;

#define LLVMIR_JIT_HAS_RW_ALIAS 1
static inline uint8_t *
llvmir_jit_wptr(uint8_t *rx_ptr)
{
    return rx_ptr + g_jit_rw_delta;
}

static void llvmir_jit_flush_all_impl(int bump_aot_epoch);

#if defined(__linux__)
static void
llvmir_jit_atfork_child(void)
{
    /* MAP_SHARED memfd stays shared across fork(). Replace the child's RX code
     * mapping with a private anonymous copy at the exact same virtual address
     * (preserving any live JIT return addresses / pointers), unmap the shared RW
     * alias, and fall back cleanly to private mprotect mode in the child so parent
     * flushes/recompiles can never clobber code executing in the forked child. */
    if (g_jit_code_rw != NULL) {
        size_t used = g_jit_code_used;
        int privatized = 0;
        if (g_jit_code_base != NULL) {
            if (used > 0U && used <= LLVMIR_JIT_CODE_BYTES) {
                uint8_t *tmp = (uint8_t *)mmap(NULL, used, PROT_READ | PROT_WRITE,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (tmp != MAP_FAILED) {
                    for (size_t i = 0; i < used; i++) tmp[i] = g_jit_code_base[i];
                    void *p = mmap(g_jit_code_base, LLVMIR_JIT_CODE_BYTES, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
                    if (p == (void *)g_jit_code_base) {
                        for (size_t i = 0; i < used; i++) g_jit_code_base[i] = tmp[i];
                        if (mprotect(g_jit_code_base, LLVMIR_JIT_CODE_BYTES, PROT_READ | PROT_EXEC) == 0) {
#if defined(LLVMIR_JIT_AARCH64)
                            __builtin___clear_cache((char *)g_jit_code_base, (char *)g_jit_code_base + used);
#endif
                            privatized = 1;
                        }
                    }
                    munmap(tmp, used);
                }
            } else {
                void *p = mmap(g_jit_code_base, LLVMIR_JIT_CODE_BYTES, PROT_READ | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
                if (p == (void *)g_jit_code_base) privatized = 1;
            }
        }
        munmap(g_jit_code_rw, LLVMIR_JIT_CODE_BYTES);
        g_jit_code_rw = NULL;
        g_jit_rw_delta = 0;
        if (!privatized) {
            /* Privatization failed (e.g., ENOMEM or strict W^X mprotect denial):
             * flush all JIT tables & bump g_jit_stat_flushes so in-flight RSB callers
             * bail cleanly to Pass 1 instead of returning into shared or non-RX pages. */
            llvmir_jit_flush_all_impl(0);
            g_jit_arena_disabled = 1;
        }
    }
}
#elif defined(__APPLE__) && defined(LLVMIR_JIT_AARCH64)
static void
llvmir_jit_atfork_child(void)
{
    /* On Darwin arm64, MAP_JIT mappings use VM_INHERIT_NONE and are unmapped in
     * the forked child. Flush all JIT tables (bumping g_jit_stat_flushes so any
     * in-flight RSB leaf return bails cleanly to Pass 1), unmap g_jit_data_base,
     * and clear arena pointers so the child lazily allocates a fresh MAP_JIT slab. */
    if (g_jit_code_base != NULL) {
        llvmir_jit_flush_all_impl(0);
        g_jit_code_base = NULL;
    }
    if (g_jit_data_base != NULL) {
        munmap(g_jit_data_base, LLVMIR_JIT_DATA_BYTES);
        g_jit_data_base = NULL;
        g_jit_shared_thunks = NULL;
    }
}
#endif

static inline int
llvmir_jit_begin_code_write(void *p_start, size_t p_len)
{
#if defined(__APPLE__) && defined(LLVMIR_JIT_AARCH64)
    (void)p_start; (void)p_len;
    pthread_jit_write_protect_np(0);
    return 1;
#else
    if (g_jit_code_rw != NULL) {
        (void)p_start; (void)p_len;
        return 1;
    }
    return mprotect(p_start, p_len, PROT_READ | PROT_WRITE) == 0;
#endif
}

static inline int
llvmir_jit_end_code_write(void *p_start, size_t p_len, void *code_ptr, size_t code_len)
{
#if defined(__APPLE__) && defined(LLVMIR_JIT_AARCH64)
    (void)p_start; (void)p_len;
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(code_ptr, code_len);
    return 1;
#else
    if (g_jit_code_rw == NULL) {
        if (mprotect(p_start, p_len, PROT_READ | PROT_EXEC) != 0) {
            return 0;
        }
    }
#ifdef LLVMIR_JIT_AARCH64
    __builtin___clear_cache((char *)code_ptr, (char *)code_ptr + code_len);
#else
    (void)code_ptr; (void)code_len;
#endif
    return 1;
#endif
}

#if defined(__APPLE__) && defined(LLVMIR_JIT_AARCH64)
static inline int
llvmir_a64_in_adrp_range(const uint8_t *code_base, const uint8_t *data_base)
{
    uintptr_t c = (uintptr_t)code_base;
    uintptr_t d = (uintptr_t)data_base;
    uintptr_t dist = (d >= c) ? (d - c) : (c - d);
    return (dist + (uintptr_t)LLVMIR_JIT_CODE_BYTES + (uintptr_t)LLVMIR_JIT_DATA_BYTES) < (1ULL << 32);
}
#endif

/* LLVMIR_JIT_ARENA_KB=<n>, for tests: flush the code arena after n KB of machine code instead of
 * 16 MB, so that short programs run through many flushes. It can only lower the limit. The value is
 * raised to 32 KB when it is smaller; methods whose code does not fit are not compiled. The mapping
 * keeps its full size. A value that is not a positive number is ignored with a warning. */
static void
llvmir_jit_read_arena_limit(void)
{
    const char *env = getenv("LLVMIR_JIT_ARENA_KB");
    if (!env || !env[0]) return;
    char *end = NULL;
    unsigned long kb = strtoul(env, &end, 10);
    if (*end != '\0' || env[0] == '-' || kb == 0UL) {
        fprintf(stderr, "[LLVM-IR Pass 2 JIT] WARNING: ignoring LLVMIR_JIT_ARENA_KB='%s' (expected a number of KB)\n", env);
        return;
    }
    if (kb >= LLVMIR_JIT_CODE_BYTES / 1024U) return;
    uint32_t bytes = (uint32_t)kb * 1024U;
    g_jit_code_limit = (bytes < LLVMIR_JIT_MIN_CODE_BYTES) ? LLVMIR_JIT_MIN_CODE_BYTES : bytes;
}

static void
llvmir_jit_init_arena(void)
{
    if (g_jit_code_base != NULL) return;
    long ps = sysconf(_SC_PAGESIZE);
    g_jit_page_size = (ps > 0) ? (size_t)ps : 4096U;

#if defined(__APPLE__) && defined(LLVMIR_JIT_AARCH64)
    uint8_t *code_region = (uint8_t *)mmap(NULL, LLVMIR_JIT_CODE_BYTES,
                                           PROT_READ | PROT_WRITE | PROT_EXEC,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (code_region == MAP_FAILED) {
        return;
    }
    uint8_t *data_region = (uint8_t *)mmap(code_region + LLVMIR_JIT_CODE_BYTES, LLVMIR_JIT_DATA_BYTES,
                                           PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (data_region != MAP_FAILED && !llvmir_a64_in_adrp_range(code_region, data_region)) {
        munmap(data_region, LLVMIR_JIT_DATA_BYTES);
        data_region = MAP_FAILED;
    }
    if (data_region == MAP_FAILED) {
        const uintptr_t step_unit = 16ULL * 1024ULL * 1024ULL;
        for (uintptr_t k = 1; k <= 16 && data_region == MAP_FAILED; k++) {
            uintptr_t delta = k * step_unit;
            uint8_t *cand = (uint8_t *)mmap(code_region + delta, LLVMIR_JIT_DATA_BYTES,
                                            PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (cand != MAP_FAILED) {
                if (llvmir_a64_in_adrp_range(code_region, cand)) {
                    data_region = cand;
                    break;
                }
                munmap(cand, LLVMIR_JIT_DATA_BYTES);
            }
            if ((uintptr_t)code_region > delta) {
                cand = (uint8_t *)mmap(code_region - delta, LLVMIR_JIT_DATA_BYTES,
                                       PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (cand != MAP_FAILED) {
                    if (llvmir_a64_in_adrp_range(code_region, cand)) {
                        data_region = cand;
                        break;
                    }
                    munmap(cand, LLVMIR_JIT_DATA_BYTES);
                }
            }
        }
    }
    if (data_region == MAP_FAILED) {
        munmap(code_region, LLVMIR_JIT_CODE_BYTES);
        return;
    }
    pthread_jit_write_protect_np(1);
    g_jit_code_base = code_region;
    g_jit_data_base = data_region;
    {
        static int darwin_atfork_registered = 0;
        if (!darwin_atfork_registered) {
            darwin_atfork_registered = 1;
            pthread_atfork(NULL, NULL, llvmir_jit_atfork_child);
        }
    }
#else
    size_t total = (size_t)LLVMIR_JIT_CODE_BYTES + (size_t)LLVMIR_JIT_DATA_BYTES;
    uint8_t *region = NULL;
#if defined(__linux__) && defined(SYS_memfd_create)
    {
        /* Dual-mapped memfd_create RX/RW alias: strict W^X (zero RWX pages) with
         * ZERO per-compile mprotect() syscalls or TLB shootdowns. Falls back to
         * mprotect() transparently if kernel/SELinux refuses executable memfd. */
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#ifndef MFD_EXEC
#define MFD_EXEC 0x0010U
#endif
        int fd = (int)syscall(SYS_memfd_create, "pharo-llvmir-jit", (unsigned int)(MFD_CLOEXEC | MFD_EXEC));
        if (fd < 0 && errno == EINVAL) {
            fd = (int)syscall(SYS_memfd_create, "pharo-llvmir-jit", (unsigned int)MFD_CLOEXEC);
        }
        if (fd >= 0) {
            if (ftruncate(fd, (off_t)LLVMIR_JIT_CODE_BYTES) == 0) {
                uint8_t *res = (uint8_t *)mmap(NULL, total, PROT_NONE,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (res != MAP_FAILED) {
                    void *rx = mmap(res, LLVMIR_JIT_CODE_BYTES, PROT_READ | PROT_EXEC,
                                    MAP_SHARED | MAP_FIXED, fd, 0);
                    void *da = (rx != MAP_FAILED)
                        ? mmap(res + LLVMIR_JIT_CODE_BYTES, LLVMIR_JIT_DATA_BYTES,
                               PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
                        : MAP_FAILED;
                    void *rw = (da != MAP_FAILED)
                        ? mmap(NULL, LLVMIR_JIT_CODE_BYTES, PROT_READ | PROT_WRITE,
                               MAP_SHARED, fd, 0)
                        : MAP_FAILED;
                    if (rx != MAP_FAILED && da != MAP_FAILED && rw != MAP_FAILED) {
                        static int linux_atfork_registered = 0;
                        region = res;
                        g_jit_code_rw = (uint8_t *)rw;
                        g_jit_rw_delta = g_jit_code_rw - region;
                        if (!linux_atfork_registered) {
                            linux_atfork_registered = 1;
                            pthread_atfork(NULL, NULL, llvmir_jit_atfork_child);
                        }
                    } else {
                        if (rw != MAP_FAILED) munmap(rw, LLVMIR_JIT_CODE_BYTES);
                        munmap(res, total);
                    }
                }
            }
            close(fd);
        }
    }
#endif
    if (region == NULL) {
        region = (uint8_t *)mmap(NULL, total, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (region == MAP_FAILED) {
            return;
        }
        /* Seal code slab RX immediately (strict W^X) */
        if (mprotect(region, LLVMIR_JIT_CODE_BYTES, PROT_READ | PROT_EXEC) != 0) {
            munmap(region, total);
            return;
        }
        g_jit_code_rw = NULL;
        g_jit_rw_delta = 0;
    }
    g_jit_code_base = region;
    g_jit_data_base = region + LLVMIR_JIT_CODE_BYTES;
#endif

    /* Reserve shared thunk pointer table at offset 0 of the RW data slab */
    g_jit_shared_thunks = (uint64_t *)g_jit_data_base;
    g_jit_shared_thunks[LLVMIR_TH_GENERIC_S0]    = (uint64_t)(uintptr_t)&llvmir_thunk_generic_s0;
    g_jit_shared_thunks[LLVMIR_TH_GENERIC_S1]    = (uint64_t)(uintptr_t)&llvmir_thunk_generic_s1;
    g_jit_shared_thunks[LLVMIR_TH_ARITH_S0]      = (uint64_t)(uintptr_t)&llvmir_thunk_arith_mixed_s0;
    g_jit_shared_thunks[LLVMIR_TH_ARITH_S1]      = (uint64_t)(uintptr_t)&llvmir_thunk_arith_mixed_s1;
    g_jit_shared_thunks[LLVMIR_TH_FLOAT_BOX]     = (uint64_t)(uintptr_t)&llvmir_thunk_float_box;
    g_jit_shared_thunks[LLVMIR_TH_MARRY_CTX]     = (uint64_t)(uintptr_t)&llvmir_jit_thunk_marry_ctx;
    g_jit_shared_thunks[LLVMIR_TH_MARRY_FCL]     = (uint64_t)(uintptr_t)&llvmir_thunk_marry_for_closure;
    g_jit_shared_thunks[LLVMIR_TH_MARRY_FCL_S0]  = (uint64_t)(uintptr_t)&llvmir_jit_thunk_marry_fcl_s0;
    g_jit_shared_thunks[LLVMIR_TH_MARRY_FCL_S1]  = (uint64_t)(uintptr_t)&llvmir_jit_thunk_marry_fcl_s1;
    g_jit_shared_thunks[LLVMIR_TH_CTX_IVAR]      = (uint64_t)(uintptr_t)&llvmir_jit_thunk_ctx_ivar;
    g_jit_shared_thunks[LLVMIR_TH_OVERFLOW]      = (uint64_t)(uintptr_t)&llvmir_thunk_overflow;
    g_jit_shared_thunks[LLVMIR_TH_EVENTS]        = (uint64_t)(uintptr_t)&llvmir_thunk_events;
    g_jit_shared_thunks[LLVMIR_TH_RETURN]        = (uint64_t)(uintptr_t)&llvmir_thunk_return;
    g_jit_shared_thunks[LLVMIR_TH_CALLER_RETURN] = (uint64_t)(uintptr_t)&llvmir_thunk_caller_return;
    g_jit_shared_thunks[LLVMIR_TH_RETURN_MISS]   = (uint64_t)(uintptr_t)&llvmir_jit_thunk_return_miss;
    g_jit_shared_thunks[LLVMIR_TH_PIC_MISS]      = (uint64_t)(uintptr_t)&llvmir_jit_thunk_pic_miss;
    g_jit_shared_thunks[LLVMIR_TH_MEGA_SEND_0]   = (uint64_t)(uintptr_t)&llvmir_jit_mega_send_0;
    g_jit_shared_thunks[LLVMIR_TH_MEGA_SEND_1]   = (uint64_t)(uintptr_t)&llvmir_jit_mega_send_1;
    g_jit_shared_thunks[LLVMIR_TH_MEGA_SEND_2]   = (uint64_t)(uintptr_t)&llvmir_jit_mega_send_2;
    g_jit_shared_thunks[LLVMIR_TH_SEND_0]        = (uint64_t)(uintptr_t)&llvmir_send_0;
    g_jit_shared_thunks[LLVMIR_TH_SEND_1]        = (uint64_t)(uintptr_t)&llvmir_send_1;
    g_jit_shared_thunks[LLVMIR_TH_SEND_2]        = (uint64_t)(uintptr_t)&llvmir_send_2;
    g_jit_shared_thunks[LLVMIR_TH_SEND_DYN]      = (uint64_t)(uintptr_t)&llvmir_send_dyn;
    g_jit_shared_thunks[LLVMIR_TH_SEND_SUPER]    = (uint64_t)(uintptr_t)&llvmir_send_super;
    g_jit_shared_thunks[LLVMIR_TH_CLOSURE_0]     = (uint64_t)(uintptr_t)&llvmir_closure_0;
    g_jit_shared_thunks[LLVMIR_TH_CLOSURE_1]     = (uint64_t)(uintptr_t)&llvmir_closure_1;

    g_jit_data_used = (uint32_t)((LLVMIR_TH_COUNT * sizeof(uint64_t) + 63U) & ~63U);
    g_jit_code_used = 0;
    g_jit_num_methods = 0;
    for (uint32_t i = 0; i < LLVMIR_JIT_MHASH_SIZE; i++) g_jit_mhash[i] = -1;

    if (!g_jit_stats_registered) {
        g_jit_stats_registered = 1;
        llvmir_jit_read_arena_limit();
        const char *env = getenv("LLVMIR_JIT_STATS");
        if (env && (env[0] == '1' || env[0] == '2')) {
            if (env[0] == '2') g_jit_prof_enabled = 1;
            atexit(llvmir_jit_print_stats);
        }
        const char *pm = getenv("LLVMIR_PERF_MAP");
        if (pm && pm[0] == '1') {
            g_jit_perf_map_enabled = 1;
            atexit(llvmir_jit_perf_map_close);
        }
#ifdef LLVM_IR_AOT
        (void)llvmir_jit_get_aot_pin_mode();
#endif
    }
}

static inline uint32_t
llvmir_retmap_idx(const char *caller_ip)
{
    uint64_t v = (uint64_t)(uintptr_t)caller_ip;
    return (uint32_t)((v ^ (v >> LLVMIR_RETMAP_BITS)) & LLVMIR_RETMAP_MASK);
}

static inline void
llvmir_retmap_put(char *caller_ip, void *resume_pc)
{
    uint32_t ix = llvmir_retmap_idx(caller_ip);
    g_jit_ret_map[ix].caller_ip = caller_ip;
    g_jit_ret_map[ix].resume_pc = resume_pc;
}

static inline uint32_t
llvmir_mhash_slot(Oop m)
{
    uint64_t h = ((uint64_t)m >> 4) * 11400714819323198485ULL;
    return (uint32_t)(h >> (64 - 15)) & LLVMIR_JIT_MHASH_MASK;
}

static LLVMIRJitMethod *
llvmir_jit_find_method(Oop m)
{
    if (!g_jit_num_methods) return NULL;
    uint32_t ix = llvmir_mhash_slot(m);
    for (uint32_t step = 0; step < LLVMIR_JIT_MHASH_SIZE; step++) {
        int32_t idx = g_jit_mhash[(ix + step) & LLVMIR_JIT_MHASH_MASK];
        if (idx == -1) return NULL;
        if (idx >= 0 && g_jit_methods[idx].valid && g_jit_methods[idx].method == m) {
            return &g_jit_methods[idx];
        }
    }
    return NULL;
}

static void *
llvmir_jit_lookup_code(Oop m)
{
    LLVMIRJitMethod *jm = llvmir_jit_find_method(m);
    return jm ? (void *)jm->code : NULL;
}

static void
llvmir_jit_mhash_insert(Oop m, int32_t idx)
{
    uint32_t ix = llvmir_mhash_slot(m);
    int32_t first_tomb = -1;
    for (uint32_t step = 0; step < LLVMIR_JIT_MHASH_SIZE; step++) {
        uint32_t pos = (ix + step) & LLVMIR_JIT_MHASH_MASK;
        int32_t cur = g_jit_mhash[pos];
        if (cur == -1) {
            g_jit_mhash[(first_tomb >= 0) ? (uint32_t)first_tomb : pos] = idx;
            return;
        }
        if (cur == -2 && first_tomb < 0) {
            first_tomb = (int32_t)pos;
        } else if (cur >= 0 && g_jit_methods[cur].method == m) {
            g_jit_mhash[pos] = idx;
            return;
        }
    }
}

static void
llvmir_jit_mhash_remove(Oop m)
{
    uint32_t ix = llvmir_mhash_slot(m);
    for (uint32_t step = 0; step < LLVMIR_JIT_MHASH_SIZE; step++) {
        uint32_t pos = (ix + step) & LLVMIR_JIT_MHASH_MASK;
        int32_t cur = g_jit_mhash[pos];
        if (cur == -1) return;
        if (cur >= 0 && g_jit_methods[cur].method == m) {
            g_jit_mhash[pos] = -2;
            return;
        }
    }
}

static inline int
llvmir_oop_in_newspace(Oop oop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    usqInt u = (usqInt)oop;
    return (u >= GIV(memoryMap)->newSpaceStart && u < GIV(memoryMap)->newSpaceEnd);
}

/* =========================================================================
 * GC, become:, and Cache Invalidation Hooks (called from interp_llvmir.c)
 * ========================================================================= */
#ifdef LLVM_IR_AOT
static void
llvmir_jit_evict_speculative_caches(void)
{
    memset(g_jit_mtbl, 0, sizeof(g_jit_mtbl));
    memset(g_jit_mega_cache, 0, sizeof(g_jit_mega_cache));
    if (!g_jit_code_base || g_jit_num_methods == 0U) return;
    uint8_t *jit_lo = g_jit_code_base;
    uint8_t *jit_hi = g_jit_code_base + LLVMIR_JIT_CODE_BYTES;
    for (uint32_t i = 0U; i < g_jit_num_methods; i++) {
        LLVMIRJitMethod *jm = &g_jit_methods[i];
        if (!jm->valid || !jm->pics) continue;
        for (uint16_t p = 0U; p < jm->num_pics; p++) {
            for (uint32_t w = 0U; w < LLVMIR_PIC_WAYS; w++) {
                LLVMIRPicSlot *ps = &jm->pics[p].ways[w];
                if (ps->target_entry != NULL && (ps->meta & 0xFFU) < 254U) {
                    uint8_t *te = (uint8_t *)ps->target_entry;
                    if (te < jit_lo || te >= jit_hi) {
                        ps->class_tag     = 0U;
                        ps->callee_method = 0;
                        ps->target_entry  = NULL;
                    }
                }
            }
        }
    }
}
#endif

static inline uint32_t
llvmir_jit_oop_class_tag(Oop o)
{
    uint32_t tag = (uint32_t)(o & 7ULL);
    if (tag != 0U) {
        return tag;
    }
    return (*(uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
}

static inline uint64_t
llvmir_jit_pack_arg_tags(const char *sp, uint32_t nargs)
{
    uint32_t a0 = 0U, a1 = 0U;
    if (nargs >= 1U) {
        a0 = llvmir_jit_oop_class_tag(*(const Oop *)(sp + (size_t)(nargs - 1U) * 8U));
    }
    if (nargs >= 2U) {
        a1 = llvmir_jit_oop_class_tag(*(const Oop *)(sp + (size_t)(nargs - 2U) * 8U));
    }
    return (uint64_t)a0 | ((uint64_t)a1 << 32);
}

/* Does `p` point into the code arena? Such an address is only valid until the next flush. */
static inline int
llvmir_jit_in_code_arena(const void *p)
{
    return g_jit_code_base != NULL
        && (uintptr_t)p >= (uintptr_t)g_jit_code_base
        && (uintptr_t)p < (uintptr_t)g_jit_code_base + (uintptr_t)LLVMIR_JIT_CODE_BYTES;
}

#ifdef LLVM_IR_AOT
/* w[13] of a methodCache entry says that the method has AOT code in the slot it names: AOT callers
 * and llvmir_rt_arith_mixed call that directly. e[7], for the callers from Pass 1, is the entry of
 * the same slot until the method is compiled by Pass 2, and then its code in the arena. The flush of
 * the arena puts the entry of the slot back, with a new tier-up count, and answers 1.
 * It answers 0 when there is no such slot: the caller must clear e[7]. */
static inline int
llvmir_jit_restore_aot_mc_entry(sqIntptr_t *e)
{
    uint32_t *w = (uint32_t *)e;
    if ((w[13] & LLVMIR_AOT_W13_FLAG) == 0U) return 0;
    uint32_t aidx = w[13] & LLVMIR_AOT_W13_IDX_MASK;
    if (aidx >= g_aot_count) return 0;
    const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT(aidx);
    if ((as->state != LLVMIR_AOT_SLOT_STATIC && as->state != LLVMIR_AOT_SLOT_LIVE)
        || as->e.jit_e0 == NULL) return 0;
    if ((const void *)e[7] != as->e.jit_e0) {
        e[7] = (sqIntptr_t)as->e.jit_e0;
        w[13] = LLVMIR_AOT_W13_FLAG | (LLVMIR_AOT_TIERUP_COUNT << LLVMIR_AOT_W13_CNT_SHIFT) | aidx;
    }
    return 1;
}
#endif

#if defined(DEBUGVM) && DEBUGVM
/* After a flush no table that survives it may hold an address in the code arena. The ReturnMap,
 * g_jit_mtbl, the megamorphic cache and the method table have just been cleared, the PICs are only
 * reachable from them and from arena code; what is left is the methodCache and the AOT slots. */
static void
llvmir_jit_assert_no_arena_refs(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        assert(!llvmir_jit_in_code_arena((const void *)GIV(methodCache)[i + 7]));
    }
#ifdef LLVM_IR_AOT
    for (uint32_t i = 0U; i < g_aot_count; i++) {
        assert(!llvmir_jit_in_code_arena(LLVMIR_AOT_SLOT(i)->e.jit_e0));
        assert(!llvmir_jit_in_code_arena(LLVMIR_AOT_SLOT(i)->e.aot_fn));
    }
#endif
}
#endif

static void
llvmir_jit_flush_all_impl(int bump_aot_epoch)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    llvmir_jit_invalidate_fast_classes();
    llvmir_clean_closure_invalidate(0);
    llvmir_mm_flush_cache();
    memset(g_jit_mega_cache, 0, sizeof(g_jit_mega_cache));
#ifdef LLVM_IR_AOT
    if (!g_jit_code_base) {
        if (bump_aot_epoch) {
            llvmir_aot_invalidate_all();
        }
        return;
    }
    /* Snapshot all live Pass 2 hotness & PIC metadata into persistent GC-safe
     * telemetry BEFORE bumping g_aot_epoch or wiping g_jit_methods (zero Oop derefs!).
     * - When bump_aot_epoch == 0 (GC / arena flush): pic_epoch stays == g_aot_epoch!
     * - When bump_aot_epoch == 1 (become: / flushMethodCache): g_aot_epoch++ right below
     *   automatically invalidates every entry's pic_epoch while preserving hotness! */
    llvmir_p2_telemetry_snapshot_all();
    if (bump_aot_epoch) {
        g_aot_epoch++;
        llvmir_aot_check_spec_epoch_bump();
        g_aot_newspace_matched = 0U;
        llvmir_aot_clear_fast_flags();
        g_aot_stat_invals++;
    }
#else
    (void)bump_aot_epoch;
    if (!g_jit_code_base) return;
#endif
    g_jit_stat_flushes++;
    g_jit_code_used = 0;
    g_jit_data_used = (uint32_t)((LLVMIR_TH_COUNT * sizeof(uint64_t) + 63U) & ~63U);
    g_jit_num_methods = 0;
    g_jit_has_newspace_refs = 0;
    g_jit_pending_pic_cnt = 0;
    g_jit_pending_pic_overflow = 0;
    memset(g_jit_ret_map, 0, sizeof(g_jit_ret_map));
    memset(g_jit_mtbl, 0, sizeof(g_jit_mtbl));
    memset(g_jit_mega_cache, 0, sizeof(g_jit_mega_cache));
    memset(g_jit_blk_cnts, 0, sizeof(g_jit_blk_cnts));
    memset(g_jit_declined_blk, 0, sizeof(g_jit_declined_blk));
    memset(g_jit_seen_bloom, 0, sizeof(g_jit_seen_bloom));
    llvmir_jit_ns_seen_clear();
    for (uint32_t i = 0; i < LLVMIR_JIT_MHASH_SIZE; i++) g_jit_mhash[i] = -1;
    /* Clear JIT entries in methodCache (in case caller wasn't flushMethodCache).
     * When !bump_aot_epoch (arena exhaustion / GC flush), keep the entries of
     * methods with AOT code (bit31 set in w[13]), which then hold the llvmir_aot_e0_* of the slot. */
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheSelector] != 0
            && GIV(methodCache)[i + MethodCacheMethod] != 0) {
            llvmir_jit_mark_seen((Oop)GIV(methodCache)[i + MethodCacheMethod]);
        }
        if (GIV(methodCache)[i + 7]) {
#ifdef LLVM_IR_AOT
            if (!bump_aot_epoch && llvmir_jit_restore_aot_mc_entry(&GIV(methodCache)[i])) continue;
#endif
            GIV(methodCache)[i + 7] = 0;
            ((uint32_t *)&GIV(methodCache)[i])[13] = (uint32_t)LLVMIR_JIT_THRESHOLD;
        }
    }
#if defined(DEBUGVM) && DEBUGVM
    llvmir_jit_assert_no_arena_refs();
#endif
}

static void
llvmir_jit_flush_all(void)
{
    llvmir_jit_flush_all_impl(1);
}

static void
llvmir_jit_flush_all_gc(void)
{
    llvmir_jit_flush_all_impl(0);
}

static void
llvmir_jit_flush_mega_cache(void)
{
    memset(g_jit_mega_cache, 0, sizeof(g_jit_mega_cache));
}

static void
llvmir_jit_flush_method_impl(sqInt methodOop, int always_inval_fc)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (always_inval_fc) {
        llvmir_jit_invalidate_fast_classes();
        llvmir_clean_closure_invalidate(0);
    }
#ifdef LLVM_IR_AOT
    g_aot_epoch++;
    llvmir_aot_check_spec_epoch_bump();
    llvmir_aot_clear_fast_flags();
    g_aot_stat_invals++;
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheMethod] == methodOop) {
            GIV(methodCache)[i + 7] = 0;
            ((uint32_t *)&GIV(methodCache)[i])[13] = llvmir_jit_initial_threshold((Oop)methodOop);
        }
    }
    /* Also clear g_jit_mtbl in case a Pass-2-declined AOT method was cached there
     * by llvmir_rt_jit_pic_miss (it won't be in g_jit_methods!). */
    {
        Oop aot_m = (Oop)methodOop;
        uint32_t mt_ix = (uint32_t)(((uint64_t)aot_m >> 4) & LLVMIR_JIT_MTBL_MASK);
        if (g_jit_mtbl[mt_ix].method == aot_m) {
            g_jit_mtbl[mt_ix].method = 0;
            g_jit_mtbl[mt_ix].code = NULL;
        }
    }
#endif
    if (!g_jit_num_methods) return;
    Oop m = (Oop)methodOop;
    int found = 0;

    /* Clear any PIC slot across all compiled methods that targets `m` */
    for (uint32_t i = 0; i < g_jit_num_methods; i++) {
        LLVMIRJitMethod *jm = &g_jit_methods[i];
        if (!jm->valid) continue;
        for (uint16_t p = 0; p < jm->num_pics; p++) {
            int cleared_site = 0;
            for (uint32_t w = 0; w < LLVMIR_PIC_WAYS; w++) {
                if (jm->pics[p].ways[w].callee_method == m) {
                    jm->pics[p].ways[w].class_tag = 0;
                    jm->pics[p].ways[w].callee_method = 0;
                    jm->pics[p].ways[w].target_entry = NULL;
                    found = 1;
                    cleared_site = 1;
                }
            }
#ifdef LLVM_IR_AOT
            if (cleared_site && jm->pic_meta) {
                llvmir_jit_pic_meta_reset_site(&jm->pic_meta[p]);
            }
#else
            (void)cleared_site;
#endif
        }
    }

    /* Clear any global megamorphic cache entries targeting `m` */
    for (uint32_t k = 0; k < LLVMIR_JIT_MEGA_SIZE; k++) {
        if (g_jit_mega_cache[k].callee_method == m) {
            g_jit_mega_cache[k].selector = 0;
            g_jit_mega_cache[k].class_tag = 0;
            g_jit_mega_cache[k].callee_method = 0;
            g_jit_mega_cache[k].target_entry = NULL;
            found = 1;
        }
    }

    /* Clear methodCache JIT entry for `m` */
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheMethod] == methodOop) {
            GIV(methodCache)[i + 7] = 0;
            ((uint32_t *)&GIV(methodCache)[i])[13] = llvmir_jit_initial_threshold(m);
            found = 1;
        }
    }

    /* Invalidate `m` itself if compiled */
    LLVMIRJitMethod *jm = llvmir_jit_find_method(m);
    if (jm) {
        found = 1;
#ifdef LLVM_IR_AOT
        if (jm->has_aot_key) {
            llvmir_p2_telemetry_invalidate_key(jm->key_header_oop, jm->key_hash, jm->key_bc_len, jm->key_lit_hash);
        }
#endif
        jm->valid = 0;
        g_jit_method_inval_gen++;
        llvmir_jit_mhash_remove(m);
        uint32_t mt_ix = (uint32_t)(((uint64_t)m >> 4) & LLVMIR_JIT_MTBL_MASK);
        if (g_jit_mtbl[mt_ix].method == m) {
            g_jit_mtbl[mt_ix].method = 0;
            g_jit_mtbl[mt_ix].code = NULL;
        }
        /* Clear ReturnMap entries belonging to `m` */
        for (uint16_t k = 0; k < jm->num_pcs; k++) {
            if (jm->pcs[k].is_send) {
                char *cip = (char *)(uintptr_t)m + jm->pcs[k].bc_off;
                uint32_t rix = llvmir_retmap_idx(cip);
                if (g_jit_ret_map[rix].caller_ip == cip) {
                    g_jit_ret_map[rix].caller_ip = NULL;
                    g_jit_ret_map[rix].resume_pc = NULL;
                }
            }
        }
    }
#ifdef LLVM_IR_AOT
    else {
        LLVMIRAotMethodKey fkey;
        if (llvmir_aot_compute_key_impl((uintptr_t)methodOop, &fkey)) {
            llvmir_p2_telemetry_invalidate_key(fkey.header_oop, fkey.hash, fkey.bc_len, fkey.lit_hash);
        }
    }
#endif
    if (found && !always_inval_fc) {
        llvmir_jit_invalidate_fast_classes();
        llvmir_clean_closure_invalidate(0);
    }
}

static void
llvmir_jit_flush_method(sqInt methodOop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    int seen = llvmir_jit_maybe_seen((Oop)methodOop);
    if (!seen) {
        int in_ns = llvmir_oop_in_newspace((Oop)methodOop);
        if (!in_ns) {
            /* An OldSpace method may back CleanBlockClosure (prim 207) verified via RO lookup
             * after a FullGC wiped g_jit_seen_bloom; invalidate clean-closure cache cheaply! */
            llvmir_clean_closure_invalidate(0);
        }
#ifdef LLVM_IR_AOT
        if (in_ns) {
            if (g_aot_newspace_matched && GIV(statFullGCs) != g_aot_newspace_fgc) {
                g_aot_newspace_matched = 0U;
            }
            if (!g_aot_newspace_matched) {
                return;
            }
            /* NewSpace method cannot be cached in OldSpace-only g_aot_fast_flags:
             * advance fast-flags epoch alongside g_aot_epoch so valid flags aren't rescanned. */
            if (g_aot_fast_flags_epoch == g_aot_epoch) {
                g_aot_epoch++;
                g_aot_fast_flags_epoch = g_aot_epoch;
            } else {
                g_aot_epoch++;
            }
            llvmir_aot_check_spec_epoch_bump();
            g_aot_stat_invals++;
            return;
        }
        g_aot_epoch++;
        llvmir_aot_check_spec_epoch_bump();
        llvmir_aot_clear_fast_flags();
        g_aot_stat_invals++;
#endif
        return;
    }
    llvmir_jit_flush_method_impl(methodOop, 1);
}

static void
llvmir_jit_flush_method_on_write(sqInt methodOop)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    int seen = llvmir_jit_maybe_seen((Oop)methodOop);
    int in_ns = llvmir_oop_in_newspace((Oop)methodOop);
    if (!seen && !in_ns) {
        llvmir_clean_closure_invalidate(0);
    }
#ifdef LLVM_IR_AOT
    /* Brand-new NewSpace CompiledMethod/CompiledBlock being constructed by OpalCompiler:
     * if unseen by JIT/methodCache AND no NewSpace method has matched AOT since the last
     * FullGC/invalidation, skip bumping g_aot_epoch & wiping g_aot_fast_flags in 2 ns!
     * (AOT RO lookup rejects NewSpace methods, and any OldSpace literalAt:put: writing a
     * NewSpace block into an OldSpace AOT method triggers this hook on the OldSpace method.) */
    if (in_ns) {
        if (g_aot_newspace_matched && GIV(statFullGCs) != g_aot_newspace_fgc) {
            g_aot_newspace_matched = 0U;
        }
        if (!seen && !g_aot_newspace_matched) {
            return;
        }
        if (!seen) {
            if (g_aot_fast_flags_epoch == g_aot_epoch) {
                g_aot_epoch++;
                g_aot_fast_flags_epoch = g_aot_epoch;
            } else {
                g_aot_epoch++;
            }
            llvmir_aot_check_spec_epoch_bump();
            g_aot_stat_invals++;
            return;
        }
    } else {
        /* OldSpace CompiledCode write: always bump AOT epoch & clear fast flags so active
         * AOT frames or inner CompiledBlocks never run stale! */
        g_aot_epoch++;
        llvmir_aot_check_spec_epoch_bump();
        llvmir_aot_clear_fast_flags();
    }
#endif
    if (!seen) {
#ifdef LLVM_IR_AOT
        g_aot_stat_invals++;
#endif
        return;
    }
    llvmir_jit_flush_method_impl(methodOop, 1);
}

static void
llvmir_jit_flush_selector(sqInt selectorOop)
{
    (void)selectorOop;
    llvmir_jit_invalidate_fast_classes();
    llvmir_clean_closure_invalidate(0);
    llvmir_mm_flush_cache();
    memset(g_jit_mega_cache, 0, sizeof(g_jit_mega_cache));
#ifdef LLVM_IR_AOT
    g_aot_epoch++;
    llvmir_aot_check_spec_epoch_bump();
    llvmir_aot_clear_fast_flags();
    g_aot_stat_invals++;
#endif
    if (!g_jit_num_methods) return;
    /* Clear all PIC slots so redefined selectors re-resolve cleanly */
    for (uint32_t i = 0; i < g_jit_num_methods; i++) {
        LLVMIRJitMethod *jm = &g_jit_methods[i];
        if (!jm->valid) continue;
        for (uint16_t p = 0; p < jm->num_pics; p++) {
            for (uint32_t w = 0; w < LLVMIR_PIC_WAYS; w++) {
                jm->pics[p].ways[w].class_tag = 0;
                jm->pics[p].ways[w].callee_method = 0;
                jm->pics[p].ways[w].target_entry = NULL;
            }
#ifdef LLVM_IR_AOT
            if (jm->pic_meta) {
                llvmir_jit_pic_meta_reset_site(&jm->pic_meta[p]);
            }
#endif
        }
    }
}

static void
llvmir_jit_on_scavenge(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    /* Clear NewSpace exact seen-set and re-mark any surviving/tenured methodCache entries
     * so unseen NewSpace writes during OpalCompiler have 0.000% false positives while
     * keeping llvmir_jit_flush_method / flush_method_on_write 100% sound! */
    llvmir_jit_ns_seen_clear();
    for (sqInt i = 0; i < MethodCacheSize; i += MethodCacheEntrySize) {
        if (GIV(methodCache)[i + MethodCacheSelector] != 0
            && GIV(methodCache)[i + MethodCacheMethod] != 0) {
            llvmir_jit_mark_seen((Oop)GIV(methodCache)[i + MethodCacheMethod]);
        }
    }
    if (!g_jit_has_newspace_refs) return;
    g_jit_stat_scav_scans++;
    usqInt ns_start = GIV(memoryMap)->newSpaceStart;
    usqInt ns_end   = GIV(memoryMap)->newSpaceEnd;
    int cleared_any = 0;

    for (uint32_t i = 0; i < g_jit_num_methods; i++) {
        LLVMIRJitMethod *jm = &g_jit_methods[i];
        if (!jm->valid) continue;
        usqInt mo = (usqInt)jm->method;
        if (jm->in_newspace || (mo >= ns_start && mo < ns_end)) {
#ifdef LLVM_IR_AOT
            llvmir_p2_telemetry_snapshot_method(jm);
#endif
            jm->valid = 0;
            llvmir_jit_mhash_remove(jm->method);
            uint32_t mt_ix = (uint32_t)(((uint64_t)jm->method >> 4) & LLVMIR_JIT_MTBL_MASK);
            if (g_jit_mtbl[mt_ix].method == jm->method) {
                g_jit_mtbl[mt_ix].method = 0;
                g_jit_mtbl[mt_ix].code = NULL;
            }
            cleared_any = 1;
            continue;
        }
        for (uint16_t p = 0; p < jm->num_pics; p++) {
            for (uint32_t w = 0; w < LLVMIR_PIC_WAYS; w++) {
                usqInt cm = (usqInt)jm->pics[p].ways[w].callee_method;
                if (cm >= ns_start && cm < ns_end) {
                    jm->pics[p].ways[w].class_tag = 0;
                    jm->pics[p].ways[w].callee_method = 0;
                    jm->pics[p].ways[w].target_entry = NULL;
                }
            }
        }
    }
    if (cleared_any) {
        /* Only clear ReturnMap entries whose caller_ip was in NewSpace;
         * OldSpace JITted methods keep all their ReturnMap entries hot! */
        for (uint32_t r = 0; r < LLVMIR_RETMAP_SIZE; r++) {
            usqInt cip = (usqInt)(uintptr_t)g_jit_ret_map[r].caller_ip;
            if (cip >= ns_start && cip < ns_end) {
                g_jit_ret_map[r].caller_ip = NULL;
                g_jit_ret_map[r].resume_pc = NULL;
            }
        }
    }
#ifdef LLVM_IR_AOT
    /* Pass-2-declined AOT methods live in g_jit_mtbl without a g_jit_methods[] entry;
     * evict any NewSpace address so a newly allocated CompiledMethod at the same address
     * can never invoke the stale AOT function! */
    for (uint32_t m = 0; m < LLVMIR_JIT_MTBL_SIZE; m++) {
        usqInt mo = (usqInt)g_jit_mtbl[m].method;
        if (mo >= ns_start && mo < ns_end) {
            g_jit_mtbl[m].method = 0;
            g_jit_mtbl[m].code = NULL;
        }
    }
#endif
    for (uint32_t k = 0; k < LLVMIR_JIT_MEGA_SIZE; k++) {
        usqInt sel = (usqInt)g_jit_mega_cache[k].selector;
        usqInt cm  = (usqInt)g_jit_mega_cache[k].callee_method;
        if ((sel >= ns_start && sel < ns_end) || (cm >= ns_start && cm < ns_end)) {
            g_jit_mega_cache[k].selector = 0;
            g_jit_mega_cache[k].class_tag = 0;
            g_jit_mega_cache[k].callee_method = 0;
            g_jit_mega_cache[k].target_entry = NULL;
        }
    }
    g_jit_has_newspace_refs = 0;
}

/* =========================================================================
 * Stencil Lookup Helpers (FP-offset temp slots, returns, etc.)
 * ========================================================================= */
static int
llvmir_fp_off_index(int32_t fp_off)
{
    switch (fp_off) {
    case  16: return 0;  case  24: return 1;  case  32: return 2;  case  40: return 3;
    case -40: return 4;  case -48: return 5;  case -56: return 6;  case -64: return 7;
    case -72: return 8;  case -80: return 9;  case -88: return 10; case -96: return 11;
    default:  return -1;
    }
}

static inline int32_t
llvmir_temp_fp_off(uint32_t idx, uint32_t num_args)
{
    if (idx < num_args) {
        return 8 + (int32_t)(num_args - idx) * 8;
    }
    return -40 + (int32_t)(num_args - idx) * 8;
}

static uint16_t
llvmir_stencil_push_temp(int32_t fp_off, uint8_t s)
{
    static const uint16_t s0[12] = {
        ST_STENCIL_PUSH_TEMP_FP_P16_S0, ST_STENCIL_PUSH_TEMP_FP_P24_S0,
        ST_STENCIL_PUSH_TEMP_FP_P32_S0, ST_STENCIL_PUSH_TEMP_FP_P40_S0,
        ST_STENCIL_PUSH_TEMP_FP_M40_S0, ST_STENCIL_PUSH_TEMP_FP_M48_S0,
        ST_STENCIL_PUSH_TEMP_FP_M56_S0, ST_STENCIL_PUSH_TEMP_FP_M64_S0,
        ST_STENCIL_PUSH_TEMP_FP_M72_S0, ST_STENCIL_PUSH_TEMP_FP_M80_S0,
        ST_STENCIL_PUSH_TEMP_FP_M88_S0, ST_STENCIL_PUSH_TEMP_FP_M96_S0,
    };
    static const uint16_t s1[12] = {
        ST_STENCIL_PUSH_TEMP_FP_P16_S1, ST_STENCIL_PUSH_TEMP_FP_P24_S1,
        ST_STENCIL_PUSH_TEMP_FP_P32_S1, ST_STENCIL_PUSH_TEMP_FP_P40_S1,
        ST_STENCIL_PUSH_TEMP_FP_M40_S1, ST_STENCIL_PUSH_TEMP_FP_M48_S1,
        ST_STENCIL_PUSH_TEMP_FP_M56_S1, ST_STENCIL_PUSH_TEMP_FP_M64_S1,
        ST_STENCIL_PUSH_TEMP_FP_M72_S1, ST_STENCIL_PUSH_TEMP_FP_M80_S1,
        ST_STENCIL_PUSH_TEMP_FP_M88_S1, ST_STENCIL_PUSH_TEMP_FP_M96_S1,
    };
    int k = llvmir_fp_off_index(fp_off);
    if (k >= 0) return s ? s1[k] : s0[k];
    return s ? ST_STENCIL_PUSH_TEMP_FP_ANY_S1 : ST_STENCIL_PUSH_TEMP_FP_ANY_S0;
}

static uint16_t
llvmir_stencil_pop_store_temp(int32_t fp_off, uint8_t s)
{
    static const uint16_t s0[12] = {
        ST_STENCIL_POP_STORE_TEMP_FP_P16_S0, ST_STENCIL_POP_STORE_TEMP_FP_P24_S0,
        ST_STENCIL_POP_STORE_TEMP_FP_P32_S0, ST_STENCIL_POP_STORE_TEMP_FP_P40_S0,
        ST_STENCIL_POP_STORE_TEMP_FP_M40_S0, ST_STENCIL_POP_STORE_TEMP_FP_M48_S0,
        ST_STENCIL_POP_STORE_TEMP_FP_M56_S0, ST_STENCIL_POP_STORE_TEMP_FP_M64_S0,
        ST_STENCIL_POP_STORE_TEMP_FP_M72_S0, ST_STENCIL_POP_STORE_TEMP_FP_M80_S0,
        ST_STENCIL_POP_STORE_TEMP_FP_M88_S0, ST_STENCIL_POP_STORE_TEMP_FP_M96_S0,
    };
    static const uint16_t s1[12] = {
        ST_STENCIL_POP_STORE_TEMP_FP_P16_S1, ST_STENCIL_POP_STORE_TEMP_FP_P24_S1,
        ST_STENCIL_POP_STORE_TEMP_FP_P32_S1, ST_STENCIL_POP_STORE_TEMP_FP_P40_S1,
        ST_STENCIL_POP_STORE_TEMP_FP_M40_S1, ST_STENCIL_POP_STORE_TEMP_FP_M48_S1,
        ST_STENCIL_POP_STORE_TEMP_FP_M56_S1, ST_STENCIL_POP_STORE_TEMP_FP_M64_S1,
        ST_STENCIL_POP_STORE_TEMP_FP_M72_S1, ST_STENCIL_POP_STORE_TEMP_FP_M80_S1,
        ST_STENCIL_POP_STORE_TEMP_FP_M88_S1, ST_STENCIL_POP_STORE_TEMP_FP_M96_S1,
    };
    int k = llvmir_fp_off_index(fp_off);
    if (k >= 0) return s ? s1[k] : s0[k];
    return s ? ST_STENCIL_POP_STORE_TEMP_FP_ANY_S1 : ST_STENCIL_POP_STORE_TEMP_FP_ANY_S0;
}

static uint16_t
llvmir_stencil_store_temp(int32_t fp_off, uint8_t s)
{
    static const uint16_t s0[12] = {
        ST_STENCIL_STORE_TEMP_FP_P16_S0, ST_STENCIL_STORE_TEMP_FP_P24_S0,
        ST_STENCIL_STORE_TEMP_FP_P32_S0, ST_STENCIL_STORE_TEMP_FP_P40_S0,
        ST_STENCIL_STORE_TEMP_FP_M40_S0, ST_STENCIL_STORE_TEMP_FP_M48_S0,
        ST_STENCIL_STORE_TEMP_FP_M56_S0, ST_STENCIL_STORE_TEMP_FP_M64_S0,
        ST_STENCIL_STORE_TEMP_FP_M72_S0, ST_STENCIL_STORE_TEMP_FP_M80_S0,
        ST_STENCIL_STORE_TEMP_FP_M88_S0, ST_STENCIL_STORE_TEMP_FP_M96_S0,
    };
    static const uint16_t s1[12] = {
        ST_STENCIL_STORE_TEMP_FP_P16_S1, ST_STENCIL_STORE_TEMP_FP_P24_S1,
        ST_STENCIL_STORE_TEMP_FP_P32_S1, ST_STENCIL_STORE_TEMP_FP_P40_S1,
        ST_STENCIL_STORE_TEMP_FP_M40_S1, ST_STENCIL_STORE_TEMP_FP_M48_S1,
        ST_STENCIL_STORE_TEMP_FP_M56_S1, ST_STENCIL_STORE_TEMP_FP_M64_S1,
        ST_STENCIL_STORE_TEMP_FP_M72_S1, ST_STENCIL_STORE_TEMP_FP_M80_S1,
        ST_STENCIL_STORE_TEMP_FP_M88_S1, ST_STENCIL_STORE_TEMP_FP_M96_S1,
    };
    int k = llvmir_fp_off_index(fp_off);
    if (k >= 0) return s ? s1[k] : s0[k];
    return s ? ST_STENCIL_STORE_TEMP_FP_ANY_S1 : ST_STENCIL_STORE_TEMP_FP_ANY_S0;
}

static uint16_t
llvmir_stencil_return_nlr(uint8_t op, uint8_t s)
{
    static const uint16_t tbl[5][2] = {
        { ST_STENCIL_RETURN_RCVR_NLR_S0,  ST_STENCIL_RETURN_RCVR_NLR_S1 },
        { ST_STENCIL_RETURN_TRUE_NLR_S0,  ST_STENCIL_RETURN_TRUE_NLR_S1 },
        { ST_STENCIL_RETURN_FALSE_NLR_S0, ST_STENCIL_RETURN_FALSE_NLR_S1 },
        { ST_STENCIL_RETURN_NIL_NLR_S0,   ST_STENCIL_RETURN_NIL_NLR_S1 },
        { ST_STENCIL_RETURN_TOP_NLR_S0,   ST_STENCIL_RETURN_TOP_NLR_S1 },
    };
    return tbl[op - 88U][s ? 1U : 0U];
}

static uint16_t
llvmir_stencil_return(uint8_t op, uint32_t na, uint8_t s)
{
    /* op: 88..94 */
    static const uint16_t tbl[7][4][2] = {
        { { ST_STENCIL_RETURN_RCVR_NA0_S0,      ST_STENCIL_RETURN_RCVR_NA0_S1 },
          { ST_STENCIL_RETURN_RCVR_NA1_S0,      ST_STENCIL_RETURN_RCVR_NA1_S1 },
          { ST_STENCIL_RETURN_RCVR_NA2_S0,      ST_STENCIL_RETURN_RCVR_NA2_S1 },
          { ST_STENCIL_RETURN_RCVR_NAN_S0,      ST_STENCIL_RETURN_RCVR_NAN_S1 } },
        { { ST_STENCIL_RETURN_TRUE_NA0_S0,      ST_STENCIL_RETURN_TRUE_NA0_S1 },
          { ST_STENCIL_RETURN_TRUE_NA1_S0,      ST_STENCIL_RETURN_TRUE_NA1_S1 },
          { ST_STENCIL_RETURN_TRUE_NA2_S0,      ST_STENCIL_RETURN_TRUE_NA2_S1 },
          { ST_STENCIL_RETURN_TRUE_NAN_S0,      ST_STENCIL_RETURN_TRUE_NAN_S1 } },
        { { ST_STENCIL_RETURN_FALSE_NA0_S0,     ST_STENCIL_RETURN_FALSE_NA0_S1 },
          { ST_STENCIL_RETURN_FALSE_NA1_S0,     ST_STENCIL_RETURN_FALSE_NA1_S1 },
          { ST_STENCIL_RETURN_FALSE_NA2_S0,     ST_STENCIL_RETURN_FALSE_NA2_S1 },
          { ST_STENCIL_RETURN_FALSE_NAN_S0,     ST_STENCIL_RETURN_FALSE_NAN_S1 } },
        { { ST_STENCIL_RETURN_NIL_NA0_S0,       ST_STENCIL_RETURN_NIL_NA0_S1 },
          { ST_STENCIL_RETURN_NIL_NA1_S0,       ST_STENCIL_RETURN_NIL_NA1_S1 },
          { ST_STENCIL_RETURN_NIL_NA2_S0,       ST_STENCIL_RETURN_NIL_NA2_S1 },
          { ST_STENCIL_RETURN_NIL_NAN_S0,       ST_STENCIL_RETURN_NIL_NAN_S1 } },
        { { ST_STENCIL_RETURN_TOP_NA0_S0,       ST_STENCIL_RETURN_TOP_NA0_S1 },
          { ST_STENCIL_RETURN_TOP_NA1_S0,       ST_STENCIL_RETURN_TOP_NA1_S1 },
          { ST_STENCIL_RETURN_TOP_NA2_S0,       ST_STENCIL_RETURN_TOP_NA2_S1 },
          { ST_STENCIL_RETURN_TOP_NAN_S0,       ST_STENCIL_RETURN_TOP_NAN_S1 } },
        { { ST_STENCIL_RETURN_NIL_BLOCK_NA0_S0, ST_STENCIL_RETURN_NIL_BLOCK_NA0_S1 },
          { ST_STENCIL_RETURN_NIL_BLOCK_NA1_S0, ST_STENCIL_RETURN_NIL_BLOCK_NA1_S1 },
          { ST_STENCIL_RETURN_NIL_BLOCK_NA2_S0, ST_STENCIL_RETURN_NIL_BLOCK_NA2_S1 },
          { ST_STENCIL_RETURN_NIL_BLOCK_NAN_S0, ST_STENCIL_RETURN_NIL_BLOCK_NAN_S1 } },
        { { ST_STENCIL_RETURN_TOP_BLOCK_NA0_S0, ST_STENCIL_RETURN_TOP_BLOCK_NA0_S1 },
          { ST_STENCIL_RETURN_TOP_BLOCK_NA1_S0, ST_STENCIL_RETURN_TOP_BLOCK_NA1_S1 },
          { ST_STENCIL_RETURN_TOP_BLOCK_NA2_S0, ST_STENCIL_RETURN_TOP_BLOCK_NA2_S1 },
          { ST_STENCIL_RETURN_TOP_BLOCK_NAN_S0, ST_STENCIL_RETURN_TOP_BLOCK_NAN_S1 } },
    };
    uint32_t na_i = (na <= 2U) ? na : 3U;
    return tbl[op - 88U][na_i][s ? 1U : 0U];
}

static inline int
llvmir_stencil_is_fused_add_imm(uint16_t st)
{
    switch (st) {
    case ST_STENCIL_FUSED_ADD_ONE_S0:
    case ST_STENCIL_FUSED_ADD_ONE_S1:
    case ST_STENCIL_FUSED_SUB_ONE_S0:
    case ST_STENCIL_FUSED_SUB_ONE_S1:
    case ST_STENCIL_FUSED_SUB_TWO_S0:
    case ST_STENCIL_FUSED_SUB_TWO_S1:
    case ST_STENCIL_FUSED_ADD_IMM_S0:
    case ST_STENCIL_FUSED_ADD_IMM_S1:
        return 1;
    default:
        return 0;
    }
}

static inline int
llvmir_stencil_guarantees_smi_tos(uint16_t st)
{
    /* ONLY stencils that NEVER reach code_end with a non-SmallInt TOS (no float/send
     * cold fallthrough, and is_send == 0). FUSED_ADD_TEMP_S1 / FUSED_SUB_TEMP_S1 are
     * intentionally excluded because their cold companion can fall through with a Float
     * or arbitrary #+/#- result. */
    switch (st) {
    case ST_STENCIL_PUSH_ZERO_S0:
    case ST_STENCIL_PUSH_ZERO_S1:
    case ST_STENCIL_PUSH_ONE_S0:
    case ST_STENCIL_PUSH_ONE_S1:
    case ST_STENCIL_PUSH_SMI_IMM_S0:
    case ST_STENCIL_PUSH_SMI_IMM_S1:
        return 1;
    default:
        return llvmir_stencil_is_fused_add_imm(st);
    }
}

static uint16_t
llvmir_stencil_prologue(uint32_t num_args, uint32_t num_nils)
{
    static const uint16_t tbl[4][6] = {
        { ST_STENCIL_JIT_PROLOGUE_NA0_NN0, ST_STENCIL_JIT_PROLOGUE_NA0_NN1,
          ST_STENCIL_JIT_PROLOGUE_NA0_NN2, ST_STENCIL_JIT_PROLOGUE_NA0_NN3,
          ST_STENCIL_JIT_PROLOGUE_NA0_NN4, ST_STENCIL_JIT_PROLOGUE_NA0_NNY },
        { ST_STENCIL_JIT_PROLOGUE_NA1_NN0, ST_STENCIL_JIT_PROLOGUE_NA1_NN1,
          ST_STENCIL_JIT_PROLOGUE_NA1_NN2, ST_STENCIL_JIT_PROLOGUE_NA1_NN3,
          ST_STENCIL_JIT_PROLOGUE_NA1_NN4, ST_STENCIL_JIT_PROLOGUE_NA1_NNY },
        { ST_STENCIL_JIT_PROLOGUE_NA2_NN0, ST_STENCIL_JIT_PROLOGUE_NA2_NN1,
          ST_STENCIL_JIT_PROLOGUE_NA2_NN2, ST_STENCIL_JIT_PROLOGUE_NA2_NN3,
          ST_STENCIL_JIT_PROLOGUE_NA2_NN4, ST_STENCIL_JIT_PROLOGUE_NA2_NNY },
        { ST_STENCIL_JIT_PROLOGUE_NAN_NN0, ST_STENCIL_JIT_PROLOGUE_NAN_NN1,
          ST_STENCIL_JIT_PROLOGUE_NAN_NN2, ST_STENCIL_JIT_PROLOGUE_NAN_NN3,
          ST_STENCIL_JIT_PROLOGUE_NAN_NN4, ST_STENCIL_JIT_PROLOGUE_NAN_NNY },
    };
    uint32_t na_i = (num_args <= 2U) ? num_args : 3U;
    uint32_t nn_i = (num_nils <= 4U) ? num_nils : 5U;
    return tbl[na_i][nn_i];
}

/* =========================================================================
 * SistaV1 Bytecode Decoder + Superinstruction Fusion + Copy-and-Patch Stitcher
 * ========================================================================= */
typedef struct {
    uint16_t pc;             /* offset from bc_start */
    uint16_t byte_len;
    uint16_t target_pc;      /* offset from bc_start (if has_target) */
    uint16_t stencil_id;
    uint16_t cold_stencil_id; /* 0xFFFF = none */
    uint8_t  has_target;
    uint8_t  is_uncond_jump;
    uint8_t  is_back_jump;
    uint8_t  is_return;
    uint8_t  is_send;
    uint8_t  uses_pic;
    uint8_t  in_tos;
    uint8_t  out_tos;
    uint8_t  need_post_flush;
    uint8_t  is_cold_fallback;
    uint8_t  pre_pad;        /* multi-byte x86-64 NOP bytes before code_off (JCC erratum mitigation) */
    int32_t  imm0;
    int32_t  imm1;
    uint32_t lit_off;        /* byte offset into method, or special selector index */
    uint16_t pic_idx;
    uint16_t pic_bc_off;     /* 0-based byte offset of the send bytecode (from bc_start) */
    uint8_t  pic_nargs;      /* send arg count for PIC metadata */
    uint8_t  pic_is_super;   /* 1 if super-send PIC stencil */
    uint32_t code_off;
    uint32_t code_end;       /* right after main stencil (before optional post_flush) */
    uint32_t total_end;      /* after optional post_flush */
    uint32_t cold_off;       /* offset in cold tail from code_dst */
    uint16_t cmp_pc;         /* fused compare+jump: offset of the comparison bytecode (from bc_start) */
    uint16_t resume_stencil_id; /* fused compare+jump: out-of-line jump taking the comparison's result; 0xFFFF = none */
    uint32_t resume_off;     /* offset of that jump in cold tail from code_dst */
} LLVMIRJitInsn;

static inline uint16_t
llvmir_cold_companion(uint16_t stencil_id)
{
    if (stencil_id >= ST_COUNT) return 0xFFFFU;
    return llvmir_stencils[stencil_id].cold_companion;
}

/* A comparison (at `cmp_pc`) fused with its conditional jump has no code address where its
 * result would be pushed. When the comparison is answered elsewhere (C, a real send) execution
 * comes back to an out-of-line copy of the jump, which pops the result like the plain bytecode. */
static inline void
llvmir_jit_set_compare_resume(LLVMIRJitInsn *ins, uint32_t cmp_pc, int jump_if_true)
{
    ins->cmp_pc = (uint16_t)cmp_pc;
    ins->resume_stencil_id = jump_if_true ? ST_STENCIL_JUMP_TRUE_COLD_S1 : ST_STENCIL_JUMP_FALSE_COLD_S1;
}

static void
llvmir_emit_x64_nops(uint8_t *dst, uint32_t n)
{
    static const uint8_t n1[1] = { 0x90 };
    static const uint8_t n2[2] = { 0x66, 0x90 };
    static const uint8_t n3[3] = { 0x0F, 0x1F, 0x00 };
    static const uint8_t n4[4] = { 0x0F, 0x1F, 0x40, 0x00 };
    static const uint8_t n5[5] = { 0x0F, 0x1F, 0x44, 0x00, 0x00 };
    static const uint8_t n6[6] = { 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00 };
    static const uint8_t n7[7] = { 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t n8[8] = { 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t n9[9] = { 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t * const tbl[10] = { NULL, n1, n2, n3, n4, n5, n6, n7, n8, n9 };
    while (n > 0U) {
        uint32_t k = (n > 9U) ? 9U : n;
        memcpy(dst, tbl[k], k);
        dst += k;
        n -= k;
    }
}

static inline uint32_t
llvmir_jcc_pad(uint32_t mod32, uint32_t bad_mask, uint32_t max_pad)
{
    if (bad_mask == 0U || bad_mask == 0xFFFFFFFFU) return 0U;
    if (((bad_mask >> (mod32 & 31U)) & 1U) == 0U) return 0U;
    for (uint32_t pad = 1U; pad <= max_pad; pad++) {
        if (((bad_mask >> ((mod32 + pad) & 31U)) & 1U) == 0U) {
            return pad;
        }
    }
    return 0U;
}

static uint32_t *llvmir_pool_find_or_add_u32(uint32_t *pool, uint32_t *len, uint32_t cap, uint32_t val);

static inline uint8_t *
llvmir_resolve_branch_target(
    LLVMIRStencilHoleKind hole, uint8_t *code_dst,
    const LLVMIRJitInsn *ins, const uint32_t *pc_to_code_off)
{
    if (hole == HOLE_TARGET)      return code_dst + pc_to_code_off[ins->target_pc];
    if (hole == HOLE_FALLTHROUGH) return code_dst + ins->code_end;
    if (hole == HOLE_COLD) {
        if (ins->cold_stencil_id == 0xFFFFU) return NULL;
        return code_dst + ins->cold_off;
    }
    return NULL;
}

static inline void *
llvmir_resolve_slot_addr(
    LLVMIRStencilHoleKind hole, const LLVMIRJitInsn *ins, uint32_t bc_start,
    LLVMIRPic *pics, uint32_t *u32_pool, uint32_t *u32_len, uint32_t u32_cap)
{
    switch (hole) {
    case HOLE_IMM0:
        return llvmir_pool_find_or_add_u32(u32_pool, u32_len, u32_cap, (uint32_t)ins->imm0);
    case HOLE_IMM1:
        return llvmir_pool_find_or_add_u32(u32_pool, u32_len, u32_cap, (uint32_t)ins->imm1);
    case HOLE_CUR_IP_OFF:
        return llvmir_pool_find_or_add_u32(
            u32_pool, u32_len, u32_cap,
            bc_start + ((ins->is_return && ins->target_pc != 0U) ? ins->target_pc : ins->pc));
    case HOLE_CALLER_IP_OFF:
        return llvmir_pool_find_or_add_u32(u32_pool, u32_len, u32_cap, bc_start + ins->pc + ins->byte_len - 1U);
    case HOLE_TARGET_IP_OFF:
        return llvmir_pool_find_or_add_u32(u32_pool, u32_len, u32_cap, bc_start + ins->target_pc);
    case HOLE_LIT_OFF:
        return llvmir_pool_find_or_add_u32(u32_pool, u32_len, u32_cap, ins->lit_off);
    case HOLE_PIC0:
        return &pics[ins->pic_idx];
    case HOLE_THUNK_GENERIC_S0:         return &g_jit_shared_thunks[LLVMIR_TH_GENERIC_S0];
    case HOLE_THUNK_GENERIC_S1:         return &g_jit_shared_thunks[LLVMIR_TH_GENERIC_S1];
    case HOLE_THUNK_ARITH_MIXED_S0:     return &g_jit_shared_thunks[LLVMIR_TH_ARITH_S0];
    case HOLE_THUNK_ARITH_MIXED_S1:     return &g_jit_shared_thunks[LLVMIR_TH_ARITH_S1];
    case HOLE_THUNK_FLOAT_BOX:          return &g_jit_shared_thunks[LLVMIR_TH_FLOAT_BOX];
    case HOLE_THUNK_MARRY_THIS_CONTEXT: return &g_jit_shared_thunks[LLVMIR_TH_MARRY_CTX];
    case HOLE_THUNK_MARRY_FOR_CLOSURE:  return &g_jit_shared_thunks[LLVMIR_TH_MARRY_FCL];
    case HOLE_THUNK_MARRY_FCL_S0:       return &g_jit_shared_thunks[LLVMIR_TH_MARRY_FCL_S0];
    case HOLE_THUNK_MARRY_FCL_S1:       return &g_jit_shared_thunks[LLVMIR_TH_MARRY_FCL_S1];
    case HOLE_THUNK_CONTEXT_IVAR:       return &g_jit_shared_thunks[LLVMIR_TH_CTX_IVAR];
    case HOLE_THUNK_OVERFLOW:           return &g_jit_shared_thunks[LLVMIR_TH_OVERFLOW];
    case HOLE_THUNK_EVENTS:             return &g_jit_shared_thunks[LLVMIR_TH_EVENTS];
    case HOLE_THUNK_RETURN:             return &g_jit_shared_thunks[LLVMIR_TH_RETURN];
    case HOLE_THUNK_CALLER_RETURN:      return &g_jit_shared_thunks[LLVMIR_TH_CALLER_RETURN];
    case HOLE_THUNK_RETURN_MISS:        return &g_jit_shared_thunks[LLVMIR_TH_RETURN_MISS];
    case HOLE_THUNK_PIC_MISS:           return &g_jit_shared_thunks[LLVMIR_TH_PIC_MISS];
    case HOLE_THUNK_MEGA_SEND_0:        return &g_jit_shared_thunks[LLVMIR_TH_MEGA_SEND_0];
    case HOLE_THUNK_MEGA_SEND_1:        return &g_jit_shared_thunks[LLVMIR_TH_MEGA_SEND_1];
    case HOLE_THUNK_MEGA_SEND_2:        return &g_jit_shared_thunks[LLVMIR_TH_MEGA_SEND_2];
    case HOLE_SEND_0:                   return &g_jit_shared_thunks[LLVMIR_TH_SEND_0];
    case HOLE_SEND_1:                   return &g_jit_shared_thunks[LLVMIR_TH_SEND_1];
    case HOLE_SEND_2:                   return &g_jit_shared_thunks[LLVMIR_TH_SEND_2];
    case HOLE_SEND_DYN:                 return &g_jit_shared_thunks[LLVMIR_TH_SEND_DYN];
    case HOLE_SEND_SUPER:               return &g_jit_shared_thunks[LLVMIR_TH_SEND_SUPER];
    case HOLE_CLOSURE_0:                return &g_jit_shared_thunks[LLVMIR_TH_CLOSURE_0];
    case HOLE_CLOSURE_1:                return &g_jit_shared_thunks[LLVMIR_TH_CLOSURE_1];
    default:                            return NULL;
    }
}

static int
llvmir_patch_stencil(
    uint8_t *dst_base, uint8_t *code_dst, const LLVMIRStencilDesc *sd,
    const LLVMIRJitInsn *ins, uint32_t bc_start,
    const uint32_t *pc_to_code_off, LLVMIRPic *pics,
    uint32_t *u32_pool, uint32_t *u32_len, uint32_t u32_cap)
{
#ifdef LLVMIR_JIT_HAS_RW_ALIAS
    uint8_t *dst_w = llvmir_jit_wptr(dst_base);
#else
    uint8_t *dst_w = dst_base;
#endif
    if (sd->size > 0) {
        memcpy(dst_w, sd->code, sd->size);
    }
    for (uint16_t r_i = 0; r_i < sd->num_relocs; r_i++) {
        const LLVMIRStencilReloc *rel = &sd->relocs[r_i];
        uint8_t *patch_site = dst_base + rel->offset;
#ifdef LLVMIR_JIT_HAS_RW_ALIAS
        uint8_t *patch_w    = llvmir_jit_wptr(patch_site);
#else
        uint8_t *patch_w    = patch_site;
#endif

        switch (rel->kind) {
        case RELOC_X64_REL32: {
            uint8_t *target_addr = llvmir_resolve_branch_target(rel->hole, code_dst, ins, pc_to_code_off);
            if (!target_addr) return 0;
            intptr_t disp = (intptr_t)target_addr - (intptr_t)patch_site + (intptr_t)rel->addend;
            if (disp < INT32_MIN || disp > INT32_MAX) return 0;
            int32_t disp32 = (int32_t)disp;
            memcpy(patch_w, &disp32, sizeof(disp32));
            break;
        }
        case RELOC_X64_IMM32:
        case RELOC_X64_IMM32S:
        case RELOC_X64_ABS64: {
            int64_t val64 = 0;
            switch (rel->hole) {
            case HOLE_IMM0:          val64 = (int64_t)ins->imm0; break;
            case HOLE_IMM1:          val64 = (int64_t)ins->imm1; break;
            case HOLE_CUR_IP_OFF:
                val64 = (int64_t)(bc_start + ((ins->is_return && ins->target_pc != 0U) ? ins->target_pc : ins->pc));
                break;
            case HOLE_CALLER_IP_OFF: val64 = (int64_t)(bc_start + ins->pc + ins->byte_len - 1U); break;
            case HOLE_TARGET_IP_OFF: val64 = (int64_t)(bc_start + ins->target_pc); break;
            case HOLE_LIT_OFF:       val64 = (int64_t)ins->lit_off; break;
            default:                 return 0;
            }
            if (rel->kind == RELOC_X64_ABS64) {
                int64_t v = val64 + (int64_t)rel->addend;
                memcpy(patch_w, &v, sizeof(v));
            } else {
                int32_t v32 = (int32_t)(val64 + (int64_t)rel->addend);
                memcpy(patch_w, &v32, sizeof(v32));
            }
            break;
        }
        case RELOC_X64_PC32: {
            void *slot_addr = (rel->hole == HOLE_SELF) ? (void *)(code_dst + ins->code_off)
                : (rel->hole == HOLE_NEXT_PC) ? (void *)(code_dst + ins->code_end)
                : llvmir_resolve_slot_addr(rel->hole, ins, bc_start, pics, u32_pool, u32_len, u32_cap);
            if (!slot_addr) return 0;
            intptr_t disp = (intptr_t)slot_addr - (intptr_t)patch_site + (intptr_t)rel->addend;
            if (disp < INT32_MIN || disp > INT32_MAX) return 0;
            int32_t disp32 = (int32_t)disp;
            memcpy(patch_w, &disp32, sizeof(disp32));
            break;
        }
        case RELOC_A64_JUMP26:
        case RELOC_A64_CALL26: {
            uint8_t *target_addr = llvmir_resolve_branch_target(rel->hole, code_dst, ins, pc_to_code_off);
            if (!target_addr) return 0;
            int64_t disp = (int64_t)(uintptr_t)target_addr - (int64_t)(uintptr_t)patch_site + (int64_t)rel->addend;
            if ((disp & 3) != 0 || disp < -(1LL << 27) || disp >= (1LL << 27)) return 0;
            uint32_t insn;
            memcpy(&insn, patch_w, sizeof(insn));
            insn = (insn & 0xFC000000U) | (((uint32_t)(disp >> 2)) & 0x03FFFFFFU);
            memcpy(patch_w, &insn, sizeof(insn));
            break;
        }
        case RELOC_A64_CONDBR19: {
            uint8_t *target_addr = llvmir_resolve_branch_target(rel->hole, code_dst, ins, pc_to_code_off);
            if (!target_addr) return 0;
            int64_t disp = (int64_t)(uintptr_t)target_addr - (int64_t)(uintptr_t)patch_site + (int64_t)rel->addend;
            if ((disp & 3) != 0 || disp < -(1LL << 20) || disp >= (1LL << 20)) return 0;
            uint32_t insn;
            memcpy(&insn, patch_w, sizeof(insn));
            insn = (insn & 0xFF00001FU) | ((((uint32_t)(disp >> 2)) & 0x7FFFFU) << 5);
            memcpy(patch_w, &insn, sizeof(insn));
            break;
        }
        case RELOC_A64_TSTBR14: {
            uint8_t *target_addr = llvmir_resolve_branch_target(rel->hole, code_dst, ins, pc_to_code_off);
            if (!target_addr) return 0;
            int64_t disp = (int64_t)(uintptr_t)target_addr - (int64_t)(uintptr_t)patch_site + (int64_t)rel->addend;
            if ((disp & 3) != 0 || disp < -(1LL << 15) || disp >= (1LL << 15)) return 0;
            uint32_t insn;
            memcpy(&insn, patch_w, sizeof(insn));
            insn = (insn & 0xFFF8001FU) | ((((uint32_t)(disp >> 2)) & 0x3FFFU) << 5);
            memcpy(patch_w, &insn, sizeof(insn));
            break;
        }
        case RELOC_A64_ADR_HI21: {
            void *slot_addr = (rel->hole == HOLE_SELF) ? (void *)(code_dst + ins->code_off)
                : (rel->hole == HOLE_NEXT_PC) ? (void *)(code_dst + ins->code_end)
                : llvmir_resolve_slot_addr(rel->hole, ins, bc_start, pics, u32_pool, u32_len, u32_cap);
            if (!slot_addr) return 0;
            uint64_t target = (uint64_t)((int64_t)(uintptr_t)slot_addr + (int64_t)rel->addend);
            uint64_t pc_page = (uint64_t)(uintptr_t)patch_site & ~0xFFFULL;
            uint64_t tgt_page = target & ~0xFFFULL;
            int64_t page_delta = (int64_t)(tgt_page - pc_page) >> 12;
            if (page_delta < -(1LL << 20) || page_delta >= (1LL << 20)) return 0;
            uint32_t imm = (uint32_t)page_delta & 0x1FFFFFU;
            uint32_t immlo = imm & 3U;
            uint32_t immhi = (imm >> 2) & 0x7FFFFU;
            uint32_t insn;
            memcpy(&insn, patch_w, sizeof(insn));
            insn = (insn & 0x9F00001FU) | (immlo << 29) | (immhi << 5);
            memcpy(patch_w, &insn, sizeof(insn));
            break;
        }
        case RELOC_A64_ADD_LO12:
        case RELOC_A64_LDST8_LO12:
        case RELOC_A64_LDST16_LO12:
        case RELOC_A64_LDST32_LO12:
        case RELOC_A64_LDST64_LO12:
        case RELOC_A64_LDST128_LO12: {
            void *slot_addr = (rel->hole == HOLE_SELF) ? (void *)(code_dst + ins->code_off)
                : (rel->hole == HOLE_NEXT_PC) ? (void *)(code_dst + ins->code_end)
                : llvmir_resolve_slot_addr(rel->hole, ins, bc_start, pics, u32_pool, u32_len, u32_cap);
            if (!slot_addr) return 0;
            uint64_t target = (uint64_t)((int64_t)(uintptr_t)slot_addr + (int64_t)rel->addend);
            uint32_t lo12 = (uint32_t)(target & 0xFFFULL);
            uint32_t sh = 0U;
            if (rel->kind == RELOC_A64_LDST16_LO12)       sh = 1U;
            else if (rel->kind == RELOC_A64_LDST32_LO12)  sh = 2U;
            else if (rel->kind == RELOC_A64_LDST64_LO12)  sh = 3U;
            else if (rel->kind == RELOC_A64_LDST128_LO12) sh = 4U;
            if ((lo12 & ((1U << sh) - 1U)) != 0U) return 0;
            uint32_t imm12 = (lo12 >> sh) & 0xFFFU;
            uint32_t insn;
            memcpy(&insn, patch_w, sizeof(insn));
            insn = (insn & 0xFFC003FFU) | (imm12 << 10);
            memcpy(patch_w, &insn, sizeof(insn));
            break;
        }
        case RELOC_A64_ABS64: {
            void *slot_addr = (rel->hole == HOLE_SELF) ? (void *)(code_dst + ins->code_off)
                : (rel->hole == HOLE_NEXT_PC) ? (void *)(code_dst + ins->code_end)
                : llvmir_resolve_slot_addr(rel->hole, ins, bc_start, pics, u32_pool, u32_len, u32_cap);
            if (!slot_addr) return 0;
            uint64_t v = (uint64_t)((int64_t)(uintptr_t)slot_addr + (int64_t)rel->addend);
            memcpy(patch_w, &v, sizeof(v));
            break;
        }
        default:
            return 0;
        }
    }
    return 1;
}

static inline uint32_t
llvmir_sista_op_len(uint8_t op)
{
    if (op < 224U) return 1U;
    if (op < 248U) return 2U;
    return 3U;
}

/* A literal send (234) or super send (235) with its optional extA / extB prefixes. */
typedef struct {
    uint32_t byte_len;    /* prefixes + the 2-byte send */
    uint32_t lit_idx;     /* iiiii + extA * 32 */
    uint32_t nargs;       /* jjj + extB * 8 (without the directed super flag) */
    uint8_t  is_super;
    uint8_t  is_directed; /* superSend with extB >= 64: send to the superclass of the stacked class */
} LLVMIRExtSend;

/* Decode `[extA a] [extB b] send/superSend iiiiijjj` at `pc`: at most one of each prefix, in either order.
 * Returns 0 for every other sequence. */
static int
llvmir_decode_ext_send(const uint8_t *bc, uint32_t bc_len, uint32_t pc, LLVMIRExtSend *out)
{
    uint32_t p = pc, ext_a = 0U;
    int32_t  ext_b = 0;
    int has_a = 0, has_b = 0;
    while (p + 1U < bc_len && (bc[p] == 224U || bc[p] == 225U)) {
        if (bc[p] == 224U) {
            if (has_a) return 0;
            has_a = 1;
            ext_a = (uint32_t)bc[p + 1U];
        } else {
            if (has_b) return 0;
            has_b = 1;
            ext_b = (int32_t)(int8_t)bc[p + 1U]; /* the first extB byte is signed */
        }
        p += 2U;
    }
    if (p + 1U >= bc_len || (bc[p] != 234U && bc[p] != 235U)) return 0;
    if (ext_b < 0) return 0; /* a negative argument count is not a legal send */
    out->is_super    = (uint8_t)(bc[p] == 235U);
    out->is_directed = (uint8_t)(out->is_super && ext_b >= 64);
    if (out->is_directed) ext_b -= 64;
    out->byte_len = p + 2U - pc;
    out->lit_idx  = (uint32_t)(bc[p + 1U] >> 3) + (ext_a << 5);
    out->nargs    = (uint32_t)(bc[p + 1U] & 7U) + ((uint32_t)ext_b << 3);
    return 1;
}

/* Decode a conditional jump starting at `jpc` (not a jump target).
 * Returns 1 if jumpFalse, 2 if jumpTrue, 0 otherwise. */
static int
llvmir_decode_cond_jump(const uint8_t *bc, uint32_t bc_len, uint32_t jpc,
                        uint32_t *out_len, int32_t *out_delta)
{
    if (jpc >= bc_len) return 0;
    uint8_t op = bc[jpc];
    if (op >= 184U && op <= 191U) {
        *out_len = 1U;
        *out_delta = (int32_t)(op - 184U) + 1;
        return 2; /* jumpTrue */
    }
    if (op >= 192U && op <= 199U) {
        *out_len = 1U;
        *out_delta = (int32_t)(op - 192U) + 1;
        return 1; /* jumpFalse */
    }
    if (op == 238U && jpc + 1U < bc_len) {
        *out_len = 2U;
        *out_delta = (int32_t)bc[jpc + 1U];
        return 2; /* jumpTrue */
    }
    if (op == 239U && jpc + 1U < bc_len) {
        *out_len = 2U;
        *out_delta = (int32_t)bc[jpc + 1U];
        return 1; /* jumpFalse */
    }
    if (op == 225U && jpc + 3U < bc_len && (bc[jpc + 2U] == 238U || bc[jpc + 2U] == 239U)) {
        *out_len = 4U;
        *out_delta = (int32_t)bc[jpc + 3U] + ((int32_t)(int8_t)bc[jpc + 1U] * 256);
        return (bc[jpc + 2U] == 238U) ? 2 : 1;
    }
    return 0;
}

/* Try to read a compile-time constant SmallInteger pushed by bytecode at `pc`,
 * whose tagged oop and shifted delta fit in int32_t. */
static int
llvmir_decode_const_smi(Oop method, uint32_t num_lits, const uint8_t *bc, uint32_t bc_len, uint32_t pc,
                        uint32_t *out_len, Oop *out_smi)
{
    uint8_t op = bc[pc];
    if (op == 80U) { *out_len = 1U; *out_smi = SMI_FROM(0); return 1; }
    if (op == 81U) { *out_len = 1U; *out_smi = SMI_FROM(1); return 1; }
    if (op == 232U && pc + 1U < bc_len) {
        *out_len = 2U;
        *out_smi = SMI_FROM((int64_t)bc[pc + 1U]);
        return 1;
    }
    if (op >= 32U && op <= 63U && (op - 32U) < num_lits) {
        Oop lit = *(Oop *)((char *)(uintptr_t)method + 16U + (size_t)(op - 32U) * 8U);
        if (OOP_IS_SMI(lit) && lit >= (Oop)INT32_MIN && lit <= (Oop)INT32_MAX) {
            *out_len = 1U;
            *out_smi = lit;
            return 1;
        }
    }
    return 0;
}

/* Stencil for a decoded literal send or super send with 0..15 arguments. */
static int
llvmir_choose_ext_send(const LLVMIRExtSend *snd, uint32_t pc, uint32_t num_lits, int is_block,
                       uint8_t in_tos, LLVMIRJitInsn *ins)
{
    static const uint16_t pic[2][4][2] = {
        { { ST_STENCIL_SEND_PIC_0_S0,       ST_STENCIL_SEND_PIC_0_S1 },
          { ST_STENCIL_SEND_PIC_1_S0,       ST_STENCIL_SEND_PIC_1_S1 },
          { ST_STENCIL_SEND_PIC_2_S0,       ST_STENCIL_SEND_PIC_2_S1 },
          { ST_STENCIL_SEND_PIC_N_S0,       ST_STENCIL_SEND_PIC_N_S1 } },
        { { ST_STENCIL_SEND_SUPER_PIC_0_S0, ST_STENCIL_SEND_SUPER_PIC_0_S1 },
          { ST_STENCIL_SEND_SUPER_PIC_1_S0, ST_STENCIL_SEND_SUPER_PIC_1_S1 },
          { ST_STENCIL_SEND_SUPER_PIC_2_S0, ST_STENCIL_SEND_SUPER_PIC_2_S1 },
          { ST_STENCIL_SEND_SUPER_PIC_N_S0, ST_STENCIL_SEND_SUPER_PIC_N_S1 } },
    };
    uint32_t na = snd->nargs;
    if (snd->lit_idx >= num_lits) return 0;
    ins->byte_len = (uint16_t)snd->byte_len; ins->out_tos = 1; ins->is_send = 1;
    if (snd->is_directed || na > 15U || (snd->is_super && is_block)) {
        /* A directed super send (super inside a block) takes the class from the stack, and a CompiledBlock
         * has no methodClass: the interpreter runs this one send, and the callee returns to code_end. */
        ins->stencil_id = in_tos ? ST_STENCIL_JIT_COLD_FALLBACK_S1 : ST_STENCIL_JIT_COLD_FALLBACK_S0;
        return 1;
    }
    ins->uses_pic = 1;
    ins->pic_bc_off = (uint16_t)pc; ins->pic_nargs = (uint8_t)na; ins->pic_is_super = snd->is_super;
    ins->lit_off = 16U + snd->lit_idx * 8U;
    ins->imm0 = (int32_t)na;
    ins->stencil_id = pic[snd->is_super][(na < 3U) ? na : 3U][in_tos ? 1U : 0U];
    return 1;
}

static int
llvmir_choose_stencil(Oop method, uint32_t num_args, uint32_t num_lits, const uint8_t *bc, uint32_t bc_len,
                      uint32_t pc, uint8_t in_tos, const uint8_t *is_target, int is_block,
                      LLVMIRJitInsn *ins)
{
    memset(ins, 0, sizeof(*ins));
    ins->resume_stencil_id = 0xFFFFU;
    ins->pc = (uint16_t)pc;
    ins->in_tos = in_tos;
    uint8_t op = bc[pc];

    /* ---------------------------------------------------------------------
     * 1. Hot Superinstruction Fusion (never merges across a jump target!)
     * --------------------------------------------------------------------- */

    /* 1.0a Dead pushNil + pop elision (0 bytes!), pushNil + ==/~~ + cond jump,
     *      and push{Rcvr,True,False,Nil} + returnTop / returnTopBlock elisions! */
    if (op == 79U && pc + 1U < bc_len && !is_target[pc + 1U]) {
        uint8_t op2 = bc[pc + 1U];
        if (op2 == 216U) {
            ins->byte_len = 2U;
            ins->out_tos = in_tos;
            ins->stencil_id = in_tos ? ST_STENCIL_EXT_NOP_S1 : ST_STENCIL_EXT_NOP_S0;
            return 1;
        }
        if (op2 == 94U) {
            ins->byte_len = 2U;
            ins->is_return = 1U;
            ins->out_tos = 0U;
            ins->stencil_id = llvmir_stencil_return(93U, num_args, in_tos);
            return 1;
        }
        if ((op2 == 118U || op2 == 120U) && pc + 2U < bc_len && !is_target[pc + 2U]) {
            uint32_t jlen = 0; int32_t jdelta = 0;
            int jkind = llvmir_decode_cond_jump(bc, bc_len, pc + 2U, &jlen, &jdelta);
            if (jkind != 0) {
                int32_t tgt = (int32_t)(pc + 2U + jlen) + jdelta;
                if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                    int want_jtrue = ((op2 == 118U) == (jkind == 2));
                    ins->byte_len = (uint16_t)(2U + jlen);
                    ins->target_pc = (uint16_t)tgt;
                    ins->has_target = 1U;
                    ins->out_tos = 0U;
                    ins->stencil_id = want_jtrue
                        ? (in_tos ? ST_STENCIL_FUSED_IS_NIL_JTRUE_S1 : ST_STENCIL_FUSED_IS_NIL_JTRUE_S0)
                        : (in_tos ? ST_STENCIL_FUSED_IS_NIL_JFALSE_S1 : ST_STENCIL_FUSED_IS_NIL_JFALSE_S0);
                    return 1;
                }
            }
        }
    }
    if (op == 83U && pc + 3U < bc_len && !is_target[pc + 1U] && !is_target[pc + 2U] && !is_target[pc + 3U]
        && bc[pc + 1U] == 79U && (bc[pc + 2U] == 118U || bc[pc + 2U] == 120U)) {
        uint32_t jlen = 0; int32_t jdelta = 0;
        int jkind = llvmir_decode_cond_jump(bc, bc_len, pc + 3U, &jlen, &jdelta);
        if (jkind != 0) {
            int32_t tgt = (int32_t)(pc + 3U + jlen) + jdelta;
            if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                int want_jtrue = ((bc[pc + 2U] == 118U) == (jkind == 2));
                ins->byte_len = (uint16_t)(3U + jlen);
                ins->target_pc = (uint16_t)tgt;
                ins->has_target = 1U;
                ins->out_tos = 0U;
                ins->stencil_id = want_jtrue
                    ? (in_tos ? ST_STENCIL_FUSED_DUP_IS_NIL_JTRUE_S1 : ST_STENCIL_FUSED_DUP_IS_NIL_JTRUE_S0)
                    : (in_tos ? ST_STENCIL_FUSED_DUP_IS_NIL_JFALSE_S1 : ST_STENCIL_FUSED_DUP_IS_NIL_JFALSE_S0);
                return 1;
            }
        }
    }
    /* 1.0a Dead push+pop elision (e.g. OpalCompiler's `pushNil; pop` after every `ifTrue:`) */
    if (op >= 76U && op <= 81U && pc + 1U < bc_len && !is_target[pc + 1U] && bc[pc + 1U] == 216U) {
        ins->byte_len = 2U;
        ins->out_tos = in_tos;
        ins->stencil_id = in_tos ? ST_STENCIL_EXT_NOP_S1 : ST_STENCIL_EXT_NOP_S0;
        return 1;
    }

    if (op >= 76U && op <= 79U && pc + 1U < bc_len && !is_target[pc + 1U] && bc[pc + 1U] == 92U) {
        uint8_t ret_op = (uint8_t)(88U + (op - 76U));
        ins->byte_len = 2U;
        ins->is_return = 1U;
        ins->out_tos = 0U;
        ins->stencil_id = is_block
            ? llvmir_stencil_return_nlr(ret_op, in_tos)
            : llvmir_stencil_return(ret_op, num_args, in_tos);
        return 1;
    }

    /* 1.0b Fused pushIvar(0..15) + returnTop (method return, State 0) & pushIvar(0..15) + send_0 */
    if (op <= 15U && pc + 1U < bc_len && !is_target[pc + 1U]) {
        uint8_t op2 = bc[pc + 1U];
        if (in_tos == 0U && !is_block && op2 == 92U) {
            ins->byte_len = 2U;
            ins->is_return = 1U;
            ins->out_tos = 0U;
            ins->imm0 = (int32_t)(SPUR_BASE_HEADER_SIZE + (int64_t)op * 8);
            if (num_args == 0U)      ins->stencil_id = ST_STENCIL_FUSED_PUSH_IVAR_RET_TOP_NA0_S0;
            else if (num_args == 1U) ins->stencil_id = ST_STENCIL_FUSED_PUSH_IVAR_RET_TOP_NA1_S0;
            else if (num_args == 2U) ins->stencil_id = ST_STENCIL_FUSED_PUSH_IVAR_RET_TOP_NA2_S0;
            else                     ins->stencil_id = ST_STENCIL_FUSED_PUSH_IVAR_RET_TOP_NAN_S0;
            return 1;
        }
        if (op2 >= 128U && op2 <= 143U && (uint32_t)(op2 - 128U) < num_lits) {
            int ok_ivar = (op >= 3U);
            if (!ok_ivar && !is_block && num_lits >= 1U) {
                Oop assoc = *(Oop *)((char *)(uintptr_t)method + 8U + (size_t)num_lits * 8U);
                if (OOP_IS_PTR(assoc) && (((*(uint32_t *)(uintptr_t)assoc) & SPUR_FWD_MASK) != 0U)) {
                    Oop mcls = *(Oop *)((char *)(uintptr_t)assoc + 16U);
                    if (OOP_IS_PTR(mcls) && (((*(uint32_t *)(uintptr_t)mcls) & SPUR_FWD_MASK) != 0U)
                        && (uint32_t)(((*(uint64_t *)(uintptr_t)mcls) >> 32) & SPUR_CLASS_INDEX_MASK) != SPUR_CLASS_CONTEXT_IDX) {
                        ok_ivar = 1;
                    }
                }
            }
            if (ok_ivar) {
                ins->byte_len = 2U; ins->out_tos = 1U; ins->is_send = 1U; ins->uses_pic = 1U;
                ins->pic_bc_off = (uint16_t)(pc + 1U); ins->pic_nargs = 0U; ins->pic_is_super = 0U;
                ins->imm0 = (int32_t)(SPUR_BASE_HEADER_SIZE + (int64_t)op * 8);
                ins->lit_off = 16U + (uint32_t)(op2 - 128U) * 8U;
                ins->stencil_id = in_tos ? ST_STENCIL_FUSED_PUSH_IVAR_SEND_PIC_0_S1 : ST_STENCIL_FUSED_PUSH_IVAR_SEND_PIC_0_S0;
                return 1;
            }
        }
        if (op2 == 234U && pc + 2U < bc_len && (bc[pc + 2U] & 7U) == 0U) {
            uint32_t lidx = (uint32_t)(bc[pc + 2U] >> 3);
            int ok_ivar = (op >= 3U);
            if (!ok_ivar && !is_block && num_lits >= 1U) {
                Oop assoc = *(Oop *)((char *)(uintptr_t)method + 8U + (size_t)num_lits * 8U);
                if (OOP_IS_PTR(assoc) && (((*(uint32_t *)(uintptr_t)assoc) & SPUR_FWD_MASK) != 0U)) {
                    Oop mcls = *(Oop *)((char *)(uintptr_t)assoc + 16U);
                    if (OOP_IS_PTR(mcls) && (((*(uint32_t *)(uintptr_t)mcls) & SPUR_FWD_MASK) != 0U)
                        && (uint32_t)(((*(uint64_t *)(uintptr_t)mcls) >> 32) & SPUR_CLASS_INDEX_MASK) != SPUR_CLASS_CONTEXT_IDX) {
                        ok_ivar = 1;
                    }
                }
            }
            if (ok_ivar && lidx < num_lits) {
                ins->byte_len = 3U; ins->out_tos = 1U; ins->is_send = 1U; ins->uses_pic = 1U;
                ins->pic_bc_off = (uint16_t)(pc + 1U); ins->pic_nargs = 0U; ins->pic_is_super = 0U;
                ins->imm0 = (int32_t)(SPUR_BASE_HEADER_SIZE + (int64_t)op * 8);
                ins->lit_off = 16U + lidx * 8U;
                ins->stencil_id = in_tos ? ST_STENCIL_FUSED_PUSH_IVAR_SEND_PIC_0_S1 : ST_STENCIL_FUSED_PUSH_IVAR_SEND_PIC_0_S0;
                return 1;
            }
        }
    }

    /* 1.0c Fused pushRcvr + send_0 (skip PC 0 so Entry-1 skip_push_rcvr keeps %r14 live!) */
    if (op == 76U && (pc > 0U || is_target[0]) && pc + 1U < bc_len && !is_target[pc + 1U]) {
        uint8_t op2 = bc[pc + 1U];
        if (op2 >= 128U && op2 <= 143U && (uint32_t)(op2 - 128U) < num_lits) {
            ins->byte_len = 2U; ins->out_tos = 1U; ins->is_send = 1U; ins->uses_pic = 1U;
            ins->pic_bc_off = (uint16_t)(pc + 1U); ins->pic_nargs = 0U; ins->pic_is_super = 0U;
            ins->lit_off = 16U + (uint32_t)(op2 - 128U) * 8U;
            ins->stencil_id = in_tos ? ST_STENCIL_FUSED_PUSH_RCVR_SEND_PIC_0_S1 : ST_STENCIL_FUSED_PUSH_RCVR_SEND_PIC_0_S0;
            return 1;
        }
        if (op2 == 234U && pc + 2U < bc_len && (bc[pc + 2U] & 7U) == 0U) {
            uint32_t lidx = (uint32_t)(bc[pc + 2U] >> 3);
            if (lidx < num_lits) {
                ins->byte_len = 3U; ins->out_tos = 1U; ins->is_send = 1U; ins->uses_pic = 1U;
                ins->pic_bc_off = (uint16_t)(pc + 1U); ins->pic_nargs = 0U; ins->pic_is_super = 0U;
                ins->lit_off = 16U + lidx * 8U;
                ins->stencil_id = in_tos ? ST_STENCIL_FUSED_PUSH_RCVR_SEND_PIC_0_S1 : ST_STENCIL_FUSED_PUSH_RCVR_SEND_PIC_0_S0;
                return 1;
            }
        }
    }

    /* 1.0d Fused pushTemp + returnTop (State 0, !is_block) & pushTemp + send_0 (State 0/1) */
    if ((op >= 64U && op <= 75U) || (op == 229U && pc + 1U < bc_len)) {
        uint32_t tlen = (op == 229U) ? 2U : 1U;
        uint32_t tidx = (op == 229U) ? (uint32_t)bc[pc + 1U] : (uint32_t)(op - 64U);
        uint32_t p2 = pc + tlen;
        if (p2 < bc_len && !is_target[p2]) {
            uint8_t op2 = bc[p2];
            if (in_tos == 0U && !is_block && op2 == 92U) {
                ins->byte_len = (uint16_t)(tlen + 1U);
                ins->is_return = 1U;
                ins->out_tos = 0U;
                ins->imm0 = llvmir_temp_fp_off(tidx, num_args);
                if (num_args == 0U)      ins->stencil_id = ST_STENCIL_FUSED_PUSH_TEMP_RET_TOP_NA0_S0;
                else if (num_args == 1U) ins->stencil_id = ST_STENCIL_FUSED_PUSH_TEMP_RET_TOP_NA1_S0;
                else if (num_args == 2U) ins->stencil_id = ST_STENCIL_FUSED_PUSH_TEMP_RET_TOP_NA2_S0;
                else                     ins->stencil_id = ST_STENCIL_FUSED_PUSH_TEMP_RET_TOP_NAN_S0;
                return 1;
            }
            if (op2 >= 128U && op2 <= 143U && (uint32_t)(op2 - 128U) < num_lits) {
                ins->byte_len = (uint16_t)(tlen + 1U); ins->out_tos = 1U; ins->is_send = 1U; ins->uses_pic = 1U;
                ins->pic_bc_off = (uint16_t)(pc + tlen); ins->pic_nargs = 0U; ins->pic_is_super = 0U;
                ins->imm0 = llvmir_temp_fp_off(tidx, num_args);
                ins->lit_off = 16U + (uint32_t)(op2 - 128U) * 8U;
                ins->stencil_id = in_tos ? ST_STENCIL_FUSED_PUSH_TEMP_SEND_PIC_0_S1 : ST_STENCIL_FUSED_PUSH_TEMP_SEND_PIC_0_S0;
                return 1;
            }
            if (op2 == 234U && p2 + 1U < bc_len && (bc[p2 + 1U] & 7U) == 0U) {
                uint32_t lidx = (uint32_t)(bc[p2 + 1U] >> 3);
                if (lidx < num_lits) {
                    ins->byte_len = (uint16_t)(tlen + 2U); ins->out_tos = 1U; ins->is_send = 1U; ins->uses_pic = 1U;
                    ins->pic_bc_off = (uint16_t)(pc + tlen); ins->pic_nargs = 0U; ins->pic_is_super = 0U;
                    ins->imm0 = llvmir_temp_fp_off(tidx, num_args);
                    ins->lit_off = 16U + lidx * 8U;
                    ins->stencil_id = in_tos ? ST_STENCIL_FUSED_PUSH_TEMP_SEND_PIC_0_S1 : ST_STENCIL_FUSED_PUSH_TEMP_SEND_PIC_0_S0;
                    return 1;
                }
            }
        }
    }

    /* 1.0 State-0 temp update fusion (`dst := src +/- 1`, `a := a + b`) */
    if (in_tos == 0U && ((op >= 64U && op <= 75U) || (op == 229U && pc + 1U < bc_len))) {
        uint32_t t1_len = (op == 229U) ? 2U : 1U;
        uint32_t t1_idx = (op == 229U) ? (uint32_t)bc[pc + 1U] : (uint32_t)(op - 64U);
        uint32_t p2 = pc + t1_len;
        if (p2 < bc_len && !is_target[p2]) {
            uint8_t op2 = bc[p2];
            /* `pushTemp(A); pushOne; send(+/-); popStoreTemp(B)` */
            if (op2 == 81U && p2 + 2U < bc_len && !is_target[p2 + 1U] && !is_target[p2 + 2U]) {
                uint8_t op3 = bc[p2 + 1U];
                uint8_t op4 = bc[p2 + 2U];
                if ((op3 == 96U || op3 == 97U)
                    && ((op4 >= 208U && op4 <= 215U) || (op4 == 242U && p2 + 3U < bc_len))) {
                    uint32_t st_len = (op4 == 242U) ? 2U : 1U;
                    uint32_t dst_idx = (op4 == 242U) ? (uint32_t)bc[p2 + 3U] : (uint32_t)(op4 - 208U);
                    ins->byte_len = (uint16_t)(t1_len + 2U + st_len);
                    ins->imm0 = llvmir_temp_fp_off(t1_idx, num_args);
                    ins->imm1 = llvmir_temp_fp_off(dst_idx, num_args);
                    ins->out_tos = 0U;
                    ins->stencil_id = (op3 == 96U)
                        ? ST_STENCIL_FUSED_ADD1_TEMP_STORE_S0
                        : ST_STENCIL_FUSED_SUB1_TEMP_STORE_S0;
                    return 1;
                }
            }
            /* `pushTemp(A); pushTemp(B); send(+); popStoreTemp(A)` */
            if ((op2 >= 64U && op2 <= 75U) || (op2 == 229U && p2 + 1U < bc_len)) {
                uint32_t t2_len = (op2 == 229U) ? 2U : 1U;
                uint32_t t2_idx = (op2 == 229U) ? (uint32_t)bc[p2 + 1U] : (uint32_t)(op2 - 64U);
                uint32_t p3 = p2 + t2_len;
                if (p3 + 1U < bc_len && !is_target[p3] && !is_target[p3 + 1U] && bc[p3] == 96U) {
                    uint8_t op4 = bc[p3 + 1U];
                    if ((op4 >= 208U && op4 <= 215U) || (op4 == 242U && p3 + 2U < bc_len)) {
                        uint32_t st_len = (op4 == 242U) ? 2U : 1U;
                        uint32_t dst_idx = (op4 == 242U) ? (uint32_t)bc[p3 + 2U] : (uint32_t)(op4 - 208U);
                        if (dst_idx == t1_idx) {
                            ins->byte_len = (uint16_t)(t1_len + t2_len + 1U + st_len);
                            ins->imm0 = llvmir_temp_fp_off(t1_idx, num_args);
                            ins->imm1 = llvmir_temp_fp_off(t2_idx, num_args);
                            ins->out_tos = 0U;
                            ins->stencil_id = ST_STENCIL_FUSED_ADD_TEMPS_STORE_S0;
                            return 1;
                        }
                    }
                }
            }
        }
    }

    /* 1a. State-1 FP-temp + arith/compare-branch (`k + prime`, `k <= size ifFalse:`) */
    if (in_tos == 1U && ((op >= 64U && op <= 75U) || (op == 229U && pc + 1U < bc_len))) {
        uint32_t tlen = (op == 229U) ? 2U : 1U;
        uint32_t tidx = (op == 229U) ? (uint32_t)bc[pc + 1U] : (uint32_t)(op - 64U);
        uint32_t op2_pc = pc + tlen;
        if (op2_pc < bc_len && !is_target[op2_pc]) {
            uint8_t op2 = bc[op2_pc];
            if (op2 == 96U || op2 == 97U) {
                ins->byte_len = (uint16_t)(tlen + 1U);
                ins->imm0 = llvmir_temp_fp_off(tidx, num_args);
                ins->out_tos = 1U;
                ins->is_send = 1U;
                ins->stencil_id = (op2 == 96U)
                    ? ST_STENCIL_FUSED_ADD_TEMP_S1
                    : ST_STENCIL_FUSED_SUB_TEMP_S1;
                return 1;
            }
            if ((op2 == 98U || op2 == 100U) && op2_pc + 1U < bc_len && !is_target[op2_pc + 1U]) {
                uint32_t jlen = 0; int32_t jdelta = 0;
                int jkind = llvmir_decode_cond_jump(bc, bc_len, op2_pc + 1U, &jlen, &jdelta);
                if (jkind == 1) { /* jumpFalse */
                    int32_t tgt = (int32_t)(op2_pc + 1U + jlen) + jdelta;
                    if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                        ins->byte_len = (uint16_t)(tlen + 1U + jlen);
                        ins->imm0 = llvmir_temp_fp_off(tidx, num_args);
                        ins->target_pc = (uint16_t)tgt;
                        ins->has_target = 1U;
                        ins->out_tos = 0U;
                        ins->stencil_id = (op2 == 100U)
                            ? ST_STENCIL_FUSED_LE_TEMP_JFALSE_S1
                            : ST_STENCIL_FUSED_LT_TEMP_JFALSE_S1;
                        llvmir_jit_set_compare_resume(ins, op2_pc, 0);
                        return 1;
                    }
                }
            }
        }
    }

    /* 1b. Constant SmallInteger + send +/- or send </<= + jumpFalse */
    {
        uint32_t clen = 0;
        Oop smi = 0;
        if (llvmir_decode_const_smi(method, num_lits, bc, bc_len, pc, &clen, &smi)) {
            uint32_t op2_pc = pc + clen;
            if (op2_pc < bc_len && !is_target[op2_pc]) {
                uint8_t op2 = bc[op2_pc];
                if (op2 == 96U || op2 == 97U) {
                    int64_t raw_delta = (op2 == 96U) ? (smi - 1) : -(smi - 1);
                    if (raw_delta >= INT32_MIN && raw_delta <= INT32_MAX) {
                        ins->byte_len = (uint16_t)(clen + 1U);
                        ins->out_tos = 1U;
                        ins->imm0 = (int32_t)raw_delta;
                        if (raw_delta == 8) {
                            ins->stencil_id = in_tos ? ST_STENCIL_FUSED_ADD_ONE_S1 : ST_STENCIL_FUSED_ADD_ONE_S0;
                        } else if (raw_delta == -8) {
                            ins->stencil_id = in_tos ? ST_STENCIL_FUSED_SUB_ONE_S1 : ST_STENCIL_FUSED_SUB_ONE_S0;
                        } else if (raw_delta == -16) {
                            ins->stencil_id = in_tos ? ST_STENCIL_FUSED_SUB_TWO_S1 : ST_STENCIL_FUSED_SUB_TWO_S0;
                        } else {
                            ins->stencil_id = in_tos ? ST_STENCIL_FUSED_ADD_IMM_S1 : ST_STENCIL_FUSED_ADD_IMM_S0;
                        }
                        return 1;
                    }
                }
                if ((op2 == 98U || op2 == 100U) && op2_pc + 1U < bc_len && !is_target[op2_pc + 1U]) {
                    uint32_t jlen = 0; int32_t jdelta = 0;
                    int jkind = llvmir_decode_cond_jump(bc, bc_len, op2_pc + 1U, &jlen, &jdelta);
                    if (jkind == 1) { /* jumpFalse */
                        int32_t tgt = (int32_t)(op2_pc + 1U + jlen) + jdelta;
                        if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                            ins->byte_len = (uint16_t)(clen + 1U + jlen);
                            ins->imm0 = (int32_t)smi;
                            ins->target_pc = (uint16_t)tgt;
                            ins->has_target = 1U;
                            ins->out_tos = 0U;
                            if (op2 == 98U) {
                                ins->stencil_id = in_tos ? ST_STENCIL_FUSED_LT_IMM_JFALSE_S1 : ST_STENCIL_FUSED_LT_IMM_JFALSE_S0;
                            } else {
                                ins->stencil_id = in_tos ? ST_STENCIL_FUSED_LE_IMM_JFALSE_S1 : ST_STENCIL_FUSED_LE_IMM_JFALSE_S0;
                            }
                            llvmir_jit_set_compare_resume(ins, op2_pc, 0);
                            return 1;
                        }
                    }
                }
            }
        }
    }

    /* 1c. Compare (<,>,<=,>=,=,~=,==,~~) + jumpFalse / jumpTrue */
    if ((op >= 98U && op <= 103U) || op == 118U || op == 120U) {
        if (pc + 1U < bc_len && !is_target[pc + 1U]) {
            uint32_t jlen = 0; int32_t jdelta = 0;
            int jkind = llvmir_decode_cond_jump(bc, bc_len, pc + 1U, &jlen, &jdelta);
            if (jkind != 0) {
                int32_t tgt = (int32_t)(pc + 1U + jlen) + jdelta;
                if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                    static const uint16_t jf[8][2] = {
                        { ST_STENCIL_FUSED_LT_JFALSE_FAST_S0,   ST_STENCIL_FUSED_LT_JFALSE_FAST_S1 },
                        { ST_STENCIL_FUSED_GT_JFALSE_FAST_S0,   ST_STENCIL_FUSED_GT_JFALSE_FAST_S1 },
                        { ST_STENCIL_FUSED_LE_JFALSE_FAST_S0,   ST_STENCIL_FUSED_LE_JFALSE_FAST_S1 },
                        { ST_STENCIL_FUSED_GE_JFALSE_FAST_S0,   ST_STENCIL_FUSED_GE_JFALSE_FAST_S1 },
                        { ST_STENCIL_FUSED_EQ_JFALSE_FAST_S0,   ST_STENCIL_FUSED_EQ_JFALSE_FAST_S1 },
                        { ST_STENCIL_FUSED_NE_JFALSE_FAST_S0,   ST_STENCIL_FUSED_NE_JFALSE_FAST_S1 },
                        { ST_STENCIL_FUSED_IDENT_JFALSE_S0,     ST_STENCIL_FUSED_IDENT_JFALSE_S1 },
                        { ST_STENCIL_FUSED_NOT_IDENT_JFALSE_S0, ST_STENCIL_FUSED_NOT_IDENT_JFALSE_S1 },
                    };
                    static const uint16_t jt[8][2] = {
                        { ST_STENCIL_FUSED_LT_JTRUE_FAST_S0,    ST_STENCIL_FUSED_LT_JTRUE_FAST_S1 },
                        { ST_STENCIL_FUSED_GT_JTRUE_FAST_S0,    ST_STENCIL_FUSED_GT_JTRUE_FAST_S1 },
                        { ST_STENCIL_FUSED_LE_JTRUE_FAST_S0,    ST_STENCIL_FUSED_LE_JTRUE_FAST_S1 },
                        { ST_STENCIL_FUSED_GE_JTRUE_FAST_S0,    ST_STENCIL_FUSED_GE_JTRUE_FAST_S1 },
                        { ST_STENCIL_FUSED_EQ_JTRUE_FAST_S0,    ST_STENCIL_FUSED_EQ_JTRUE_FAST_S1 },
                        { ST_STENCIL_FUSED_NE_JTRUE_FAST_S0,    ST_STENCIL_FUSED_NE_JTRUE_FAST_S1 },
                        { ST_STENCIL_FUSED_IDENT_JTRUE_S0,      ST_STENCIL_FUSED_IDENT_JTRUE_S1 },
                        { ST_STENCIL_FUSED_NOT_IDENT_JTRUE_S0,  ST_STENCIL_FUSED_NOT_IDENT_JTRUE_S1 },
                    };
                    uint32_t ci = (op <= 103U) ? (op - 98U) : (op == 118U ? 6U : 7U);
                    ins->byte_len = (uint16_t)(1U + jlen);
                    ins->target_pc = (uint16_t)tgt;
                    ins->has_target = 1U;
                    ins->out_tos = 0U;
                    ins->stencil_id = (jkind == 1) ? jf[ci][in_tos] : jt[ci][in_tos];
                    if (op <= 103U) llvmir_jit_set_compare_resume(ins, pc, jkind != 1);
                    return 1;
                }
            }
        }
    }

    /* ---------------------------------------------------------------------
     * 2. Individual SistaV1 Bytecodes
     * --------------------------------------------------------------------- */
    if (op <= 15U) {
        static const uint16_t s0[16] = {
            ST_STENCIL_PUSH_IVAR_0_S0,  ST_STENCIL_PUSH_IVAR_1_S0,
            ST_STENCIL_PUSH_IVAR_2_S0,  ST_STENCIL_PUSH_IVAR_3_S0,
            ST_STENCIL_PUSH_IVAR_4_S0,  ST_STENCIL_PUSH_IVAR_5_S0,
            ST_STENCIL_PUSH_IVAR_6_S0,  ST_STENCIL_PUSH_IVAR_7_S0,
            ST_STENCIL_PUSH_IVAR_8_S0,  ST_STENCIL_PUSH_IVAR_9_S0,
            ST_STENCIL_PUSH_IVAR_10_S0, ST_STENCIL_PUSH_IVAR_11_S0,
            ST_STENCIL_PUSH_IVAR_12_S0, ST_STENCIL_PUSH_IVAR_13_S0,
            ST_STENCIL_PUSH_IVAR_14_S0, ST_STENCIL_PUSH_IVAR_15_S0,
        };
        static const uint16_t s1[16] = {
            ST_STENCIL_PUSH_IVAR_0_S1,  ST_STENCIL_PUSH_IVAR_1_S1,
            ST_STENCIL_PUSH_IVAR_2_S1,  ST_STENCIL_PUSH_IVAR_3_S1,
            ST_STENCIL_PUSH_IVAR_4_S1,  ST_STENCIL_PUSH_IVAR_5_S1,
            ST_STENCIL_PUSH_IVAR_6_S1,  ST_STENCIL_PUSH_IVAR_7_S1,
            ST_STENCIL_PUSH_IVAR_8_S1,  ST_STENCIL_PUSH_IVAR_9_S1,
            ST_STENCIL_PUSH_IVAR_10_S1, ST_STENCIL_PUSH_IVAR_11_S1,
            ST_STENCIL_PUSH_IVAR_12_S1, ST_STENCIL_PUSH_IVAR_13_S1,
            ST_STENCIL_PUSH_IVAR_14_S1, ST_STENCIL_PUSH_IVAR_15_S1,
        };
        ins->byte_len = 1U; ins->out_tos = 1U;
        ins->stencil_id = in_tos ? s1[op] : s0[op];
        return 1;
    }
    if (op <= 31U) {
        static const uint16_t s0[8] = {
            ST_STENCIL_PUSH_LIT_VAR_0_S0, ST_STENCIL_PUSH_LIT_VAR_1_S0,
            ST_STENCIL_PUSH_LIT_VAR_2_S0, ST_STENCIL_PUSH_LIT_VAR_3_S0,
            ST_STENCIL_PUSH_LIT_VAR_4_S0, ST_STENCIL_PUSH_LIT_VAR_5_S0,
            ST_STENCIL_PUSH_LIT_VAR_6_S0, ST_STENCIL_PUSH_LIT_VAR_7_S0,
        };
        static const uint16_t s1[8] = {
            ST_STENCIL_PUSH_LIT_VAR_0_S1, ST_STENCIL_PUSH_LIT_VAR_1_S1,
            ST_STENCIL_PUSH_LIT_VAR_2_S1, ST_STENCIL_PUSH_LIT_VAR_3_S1,
            ST_STENCIL_PUSH_LIT_VAR_4_S1, ST_STENCIL_PUSH_LIT_VAR_5_S1,
            ST_STENCIL_PUSH_LIT_VAR_6_S1, ST_STENCIL_PUSH_LIT_VAR_7_S1,
        };
        uint32_t k = op - 16U;
        ins->byte_len = 1U; ins->out_tos = 1U;
        if (k < 8U) {
            ins->stencil_id = in_tos ? s1[k] : s0[k];
        } else {
            ins->imm0 = (int32_t)k;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_LIT_VAR_U8_S1 : ST_STENCIL_PUSH_LIT_VAR_U8_S0;
        }
        return 1;
    }
    if (op <= 63U) {
        static const uint16_t s0[16] = {
            ST_STENCIL_PUSH_LIT_0_S0,  ST_STENCIL_PUSH_LIT_1_S0,
            ST_STENCIL_PUSH_LIT_2_S0,  ST_STENCIL_PUSH_LIT_3_S0,
            ST_STENCIL_PUSH_LIT_4_S0,  ST_STENCIL_PUSH_LIT_5_S0,
            ST_STENCIL_PUSH_LIT_6_S0,  ST_STENCIL_PUSH_LIT_7_S0,
            ST_STENCIL_PUSH_LIT_8_S0,  ST_STENCIL_PUSH_LIT_9_S0,
            ST_STENCIL_PUSH_LIT_10_S0, ST_STENCIL_PUSH_LIT_11_S0,
            ST_STENCIL_PUSH_LIT_12_S0, ST_STENCIL_PUSH_LIT_13_S0,
            ST_STENCIL_PUSH_LIT_14_S0, ST_STENCIL_PUSH_LIT_15_S0,
        };
        static const uint16_t s1[16] = {
            ST_STENCIL_PUSH_LIT_0_S1,  ST_STENCIL_PUSH_LIT_1_S1,
            ST_STENCIL_PUSH_LIT_2_S1,  ST_STENCIL_PUSH_LIT_3_S1,
            ST_STENCIL_PUSH_LIT_4_S1,  ST_STENCIL_PUSH_LIT_5_S1,
            ST_STENCIL_PUSH_LIT_6_S1,  ST_STENCIL_PUSH_LIT_7_S1,
            ST_STENCIL_PUSH_LIT_8_S1,  ST_STENCIL_PUSH_LIT_9_S1,
            ST_STENCIL_PUSH_LIT_10_S1, ST_STENCIL_PUSH_LIT_11_S1,
            ST_STENCIL_PUSH_LIT_12_S1, ST_STENCIL_PUSH_LIT_13_S1,
            ST_STENCIL_PUSH_LIT_14_S1, ST_STENCIL_PUSH_LIT_15_S1,
        };
        uint32_t k = op - 32U;
        ins->byte_len = 1U; ins->out_tos = 1U;
        if (k < 16U) {
            ins->stencil_id = in_tos ? s1[k] : s0[k];
        } else {
            ins->imm0 = (int32_t)k;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_LIT_U8_S1 : ST_STENCIL_PUSH_LIT_U8_S0;
        }
        return 1;
    }
    if (op <= 75U) {
        int32_t fp_off = llvmir_temp_fp_off(op - 64U, num_args);
        ins->byte_len = 1U; ins->out_tos = 1U; ins->imm0 = fp_off;
        ins->stencil_id = llvmir_stencil_push_temp(fp_off, in_tos);
        return 1;
    }

    switch (op) {
    case 76: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_RCVR_S1 : ST_STENCIL_PUSH_RCVR_S0; return 1;
    case 77: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_TRUE_S1 : ST_STENCIL_PUSH_TRUE_S0; return 1;
    case 78: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_FALSE_S1 : ST_STENCIL_PUSH_FALSE_S0; return 1;
    case 79: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_NIL_S1 : ST_STENCIL_PUSH_NIL_S0; return 1;
    case 80: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_ZERO_S1 : ST_STENCIL_PUSH_ZERO_S0; return 1;
    case 81: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_ONE_S1 : ST_STENCIL_PUSH_ONE_S0; return 1;
    case 82: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_THIS_CONTEXT_S1 : ST_STENCIL_PUSH_THIS_CONTEXT_S0; return 1;
    case 83: ins->byte_len = 1; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_DUP_S1 : ST_STENCIL_DUP_S0; return 1;

    case 88: case 89: case 90: case 91: case 92:
        ins->byte_len = 1; ins->is_return = 1; ins->out_tos = 0;
        ins->stencil_id = is_block
            ? llvmir_stencil_return_nlr(op, in_tos)
            : llvmir_stencil_return(op, num_args, in_tos);
        return 1;
    case 93: case 94:
        ins->byte_len = 1; ins->is_return = 1; ins->out_tos = 0;
        ins->stencil_id = llvmir_stencil_return(op, num_args, in_tos);
        return 1;
    case 95:
        ins->byte_len = 1; ins->out_tos = in_tos;
        ins->stencil_id = in_tos ? ST_STENCIL_EXT_NOP_S1 : ST_STENCIL_EXT_NOP_S0;
        return 1;

    case 96:  ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_ADD_FAST_S1 : ST_STENCIL_SEND_ADD_S0; return 1;
    case 97:  ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_SUB_FAST_S1 : ST_STENCIL_SEND_SUB_S0; return 1;
    case 98:  ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_LT_FAST_S1 : ST_STENCIL_SEND_LT_FAST_S0; return 1;
    case 99:  ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_GT_FAST_S1 : ST_STENCIL_SEND_GT_FAST_S0; return 1;
    case 100: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_LE_FAST_S1 : ST_STENCIL_SEND_LE_FAST_S0; return 1;
    case 101: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_GE_FAST_S1 : ST_STENCIL_SEND_GE_FAST_S0; return 1;
    case 102: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_EQ_FAST_S1 : ST_STENCIL_SEND_EQ_FAST_S0; return 1;
    case 103: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_NE_FAST_S1 : ST_STENCIL_SEND_NE_FAST_S0; return 1;
    case 104: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_MUL_FAST_S1 : ST_STENCIL_SEND_MUL_S0; return 1;
    case 105: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_DIV_S1 : ST_STENCIL_SEND_DIV_S0; return 1;
    case 106: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_MOD_S1 : ST_STENCIL_SEND_MOD_S0; return 1;
    case 107: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_MAKE_POINT_S1 : ST_STENCIL_SEND_MAKE_POINT_S0; return 1;
    case 108: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_BITSHIFT_S1 : ST_STENCIL_SEND_BITSHIFT_S0; return 1;
    case 109: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_INTDIV_S1 : ST_STENCIL_SEND_INTDIV_S0; return 1;
    case 110: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_BITAND_S1 : ST_STENCIL_SEND_BITAND_S0; return 1;
    case 111: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_BITOR_S1 : ST_STENCIL_SEND_BITOR_S0; return 1;
    case 112: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_AT_FAST_S1 : ST_STENCIL_SEND_AT_S0; return 1;
    case 113:
        if (in_tos && pc + 1U < bc_len && !is_target[pc + 1U] && bc[pc + 1U] == 216U) {
            ins->byte_len = 2; ins->out_tos = 0; ins->is_send = 0;
            ins->stencil_id = ST_STENCIL_SEND_AT_PUT_POP_FAST_S1;
            return 1;
        }
        ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1;
        ins->stencil_id = in_tos ? ST_STENCIL_SEND_AT_PUT_FAST_S1 : ST_STENCIL_SEND_AT_PUT_S0;
        return 1;
    case 114: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_SIZE_FAST_S1 : ST_STENCIL_SEND_SIZE_FAST_S0; return 1;
    case 118: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_IDENTICAL_S1 : ST_STENCIL_SEND_IDENTICAL_S0; return 1;
    case 119: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_CLASS_S1 : ST_STENCIL_SEND_CLASS_S0; return 1;
    case 120: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_NOT_IDENTICAL_S1 : ST_STENCIL_SEND_NOT_IDENTICAL_S0; return 1;
    case 121: /* #value (special selector 25, 0-arg) -> 4-way RSB PIC (FullBlockClosure / Valuable!) */
        ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->uses_pic = 1;
        ins->pic_bc_off = (uint16_t)pc; ins->pic_nargs = 0U; ins->pic_is_super = 0U;
        ins->lit_off = 25U;
        ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_SPECIAL_0_S1 : ST_STENCIL_SEND_PIC_SPECIAL_0_S0;
        return 1;
    case 122: /* #value: (special selector 26, 1-arg) -> 4-way RSB PIC (FullBlockClosure / Character class!) */
        ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->uses_pic = 1;
        ins->pic_bc_off = (uint16_t)pc; ins->pic_nargs = 1U; ins->pic_is_super = 0U;
        ins->lit_off = 26U;
        ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_SPECIAL_1_S1 : ST_STENCIL_SEND_PIC_SPECIAL_1_S0;
        return 1;

    case 126: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_POINT_X_S1 : ST_STENCIL_SEND_POINT_X_S0; return 1;
    case 127: ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->stencil_id = in_tos ? ST_STENCIL_SEND_POINT_Y_S1 : ST_STENCIL_SEND_POINT_Y_S0; return 1;

    /* Special selector sends (115..117, 123..125) -> 4-way PIC! */
    case 115: case 116: case 117:
    case 123: case 124: case 125: {
        DECL_MAYBE_SQ_GLOBAL_STRUCT;
        uint32_t sp_idx = op - 96U;
        Oop spls = (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + SpecialSelectors * 8U));
        uint32_t na = (uint32_t)(*(Oop *)((char *)(uintptr_t)spls + 16U + (size_t)sp_idx * 16U) >> 3);
        ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->uses_pic = 1;
        ins->pic_bc_off = (uint16_t)pc; ins->pic_nargs = (uint8_t)na; ins->pic_is_super = 0U;
        ins->lit_off = sp_idx;
        if (na == 0U) {
            ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_SPECIAL_0_S1 : ST_STENCIL_SEND_PIC_SPECIAL_0_S0;
        } else if (na == 1U) {
            ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_SPECIAL_1_S1 : ST_STENCIL_SEND_PIC_SPECIAL_1_S0;
        } else if (na == 2U) {
            ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_SPECIAL_2_S1 : ST_STENCIL_SEND_PIC_SPECIAL_2_S0;
        } else {
            ins->uses_pic = 0; ins->is_cold_fallback = 1; ins->out_tos = 0;
            ins->stencil_id = in_tos ? ST_STENCIL_JIT_COLD_FALLBACK_S1 : ST_STENCIL_JIT_COLD_FALLBACK_S0;
        }
        return 1;
    }

    case 216:
        ins->byte_len = 1; ins->out_tos = 0;
        ins->stencil_id = in_tos ? ST_STENCIL_POP_S1 : ST_STENCIL_POP_S0;
        return 1;

    /* Extended 2-byte and 3-byte bytecodes */
    case 224: { /* extA: extends literal/ivar/send/closure index of immediately following op! */
        if (pc + 3U >= bc_len) return 0;
        LLVMIRExtSend snd;
        if (llvmir_decode_ext_send(bc, bc_len, pc, &snd)) {
            return llvmir_choose_ext_send(&snd, pc, num_lits, is_block, in_tos, ins);
        }
        uint32_t ext_a = (uint32_t)bc[pc + 1U];
        uint8_t op2 = bc[pc + 2U];
        uint8_t b1 = bc[pc + 3U];
        if (op2 == 226U && ((ext_a << 8) | b1) > 2U) {
            ins->byte_len = 4; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_IVAR_U8_S1 : ST_STENCIL_PUSH_IVAR_U8_S0;
            return 1;
        }
        if (op2 == 227U) {
            ins->byte_len = 4; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_LIT_VAR_U8_S1 : ST_STENCIL_PUSH_LIT_VAR_U8_S0;
            return 1;
        }
        if (op2 == 228U) {
            ins->byte_len = 4; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_LIT_U8_S1 : ST_STENCIL_PUSH_LIT_U8_S0;
            return 1;
        }
        if (op2 == 233U) {
            ins->byte_len = 4; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_CHAR_U8_S1 : ST_STENCIL_PUSH_CHAR_U8_S0;
            return 1;
        }
        if (op2 == 240U) {
            ins->byte_len = 4; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->out_tos = 0;
            ins->stencil_id = in_tos ? ST_STENCIL_POP_STORE_IVAR_U8_S1 : ST_STENCIL_POP_STORE_IVAR_U8_S0;
            return 1;
        }
        if (op2 == 243U) {
            ins->byte_len = 4; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->out_tos = in_tos;
            ins->stencil_id = in_tos ? ST_STENCIL_STORE_IVAR_U8_S1 : ST_STENCIL_STORE_IVAR_U8_S0;
            return 1;
        }
        if (op2 == 249U && pc + 4U < bc_len) {
            ins->byte_len = 5; ins->imm0 = (int32_t)((ext_a << 8) | b1); ins->imm1 = bc[pc + 4U]; ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_FULL_CLOSURE_S1 : ST_STENCIL_PUSH_FULL_CLOSURE_S0;
            return 1;
        }
        return 0;
    }
    case 225: { /* extB */
        LLVMIRExtSend snd;
        if (llvmir_decode_ext_send(bc, bc_len, pc, &snd)) {
            return llvmir_choose_ext_send(&snd, pc, num_lits, is_block, in_tos, ins);
        }
        if (pc + 3U < bc_len && bc[pc + 2U] == 237U) {
            int32_t delta = (int32_t)bc[pc + 3U] + ((int32_t)(int8_t)bc[pc + 1U] * 256);
            int32_t tgt = (int32_t)(pc + 4U) + delta;
            if (tgt < 0 || (uint32_t)tgt >= bc_len) return 0;
            ins->byte_len = 4; ins->has_target = 1; ins->is_uncond_jump = 1;
            ins->target_pc = (uint16_t)tgt;
            if (delta < 0) {
                ins->is_back_jump = 1;
                ins->out_tos = 0;
                ins->stencil_id = in_tos ? ST_STENCIL_JUMP_BACK_FLUSH_S1 : ST_STENCIL_JUMP_BACK_S0;
            } else if (bc[tgt] == 92U || bc[tgt] == 94U) {
                /* Jump-to-return fusion (eliminates jump before returnTop / returnTopBlock!) */
                ins->has_target = 0; ins->is_uncond_jump = 0; ins->is_return = 1; ins->out_tos = 0;
                ins->target_pc = (uint16_t)tgt;
                ins->stencil_id = (bc[tgt] == 92U && is_block)
                    ? llvmir_stencil_return_nlr(92U, in_tos)
                    : llvmir_stencil_return(bc[tgt], num_args, in_tos);
            } else {
                ins->out_tos = in_tos;
                ins->stencil_id = in_tos ? ST_STENCIL_JUMP_FWD_S1 : ST_STENCIL_JUMP_FWD_S0;
            }
            return 1;
        }
        if (pc + 3U < bc_len && (bc[pc + 2U] == 238U || bc[pc + 2U] == 239U)) {
            int32_t delta = (int32_t)bc[pc + 3U] + ((int32_t)(int8_t)bc[pc + 1U] * 256);
            int32_t tgt = (int32_t)(pc + 4U) + delta;
            if (tgt < 0 || (uint32_t)tgt >= bc_len) return 0;
            ins->byte_len = 4; ins->has_target = 1; ins->target_pc = (uint16_t)tgt;
            ins->out_tos = 0;
            ins->stencil_id = (bc[pc + 2U] == 238U)
                ? (in_tos ? ST_STENCIL_JUMP_TRUE_S1 : ST_STENCIL_JUMP_TRUE_S0)
                : (in_tos ? ST_STENCIL_JUMP_FALSE_S1 : ST_STENCIL_JUMP_FALSE_S0);
            return 1;
        }
        if (pc + 3U < bc_len && bc[pc + 2U] == 232U) {
            int32_t val = (int32_t)bc[pc + 3U] + ((int32_t)(int8_t)bc[pc + 1U] * 256);
            ins->byte_len = 4; ins->out_tos = 1;
            ins->imm0 = (int32_t)SMI_FROM((int64_t)val);
            ins->stencil_id = in_tos ? ST_STENCIL_PUSH_SMI_IMM_S1 : ST_STENCIL_PUSH_SMI_IMM_S0;
            return 1;
        }
        return 0; /* Multi-extB or rare extended op: let Pass 1 run this method */
    }

    case 226: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_IVAR_U8_S1 : ST_STENCIL_PUSH_IVAR_U8_S0; return 1;
    case 227: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_LIT_VAR_U8_S1 : ST_STENCIL_PUSH_LIT_VAR_U8_S0; return 1;
    case 228: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_LIT_U8_S1 : ST_STENCIL_PUSH_LIT_U8_S0; return 1;
    case 229: {
        int32_t fp_off = llvmir_temp_fp_off(bc[pc + 1], num_args);
        ins->byte_len = 2; ins->imm0 = fp_off; ins->out_tos = 1;
        ins->stencil_id = llvmir_stencil_push_temp(fp_off, in_tos);
        return 1;
    }
    case 231: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_NEW_ARRAY_S1 : ST_STENCIL_PUSH_NEW_ARRAY_S0; return 1;
    case 232: ins->byte_len = 2; ins->imm0 = (int32_t)SMI_FROM((int64_t)bc[pc + 1]); ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_SMI_IMM_S1 : ST_STENCIL_PUSH_SMI_IMM_S0; return 1;
    case 233: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = 1; ins->stencil_id = in_tos ? ST_STENCIL_PUSH_CHAR_U8_S1 : ST_STENCIL_PUSH_CHAR_U8_S0; return 1;
    case 234:
    case 235: {
        LLVMIRExtSend snd;
        if (!llvmir_decode_ext_send(bc, bc_len, pc, &snd)) return 0;
        return llvmir_choose_ext_send(&snd, pc, num_lits, is_block, in_tos, ins);
    }
    case 237: {
        uint32_t tgt = pc + 2U + bc[pc + 1];
        if (tgt >= bc_len) return 0;
        ins->byte_len = 2;
        if (bc[tgt] == 92U || bc[tgt] == 94U) {
            ins->is_return = 1; ins->out_tos = 0; ins->target_pc = (uint16_t)tgt;
            ins->stencil_id = (bc[tgt] == 92U && is_block)
                ? llvmir_stencil_return_nlr(92U, in_tos)
                : llvmir_stencil_return(bc[tgt], num_args, in_tos);
            return 1;
        }
        ins->has_target = 1; ins->is_uncond_jump = 1;
        ins->target_pc = (uint16_t)tgt; ins->out_tos = in_tos;
        ins->stencil_id = in_tos ? ST_STENCIL_JUMP_FWD_S1 : ST_STENCIL_JUMP_FWD_S0;
        return 1;
    }
    case 238: {
        uint32_t tgt = pc + 2U + bc[pc + 1];
        if (tgt >= bc_len) return 0;
        ins->byte_len = 2; ins->has_target = 1; ins->target_pc = (uint16_t)tgt; ins->out_tos = 0;
        ins->stencil_id = in_tos ? ST_STENCIL_JUMP_TRUE_S1 : ST_STENCIL_JUMP_TRUE_S0;
        return 1;
    }
    case 239: {
        uint32_t tgt = pc + 2U + bc[pc + 1];
        if (tgt >= bc_len) return 0;
        ins->byte_len = 2; ins->has_target = 1; ins->target_pc = (uint16_t)tgt; ins->out_tos = 0;
        ins->stencil_id = in_tos ? ST_STENCIL_JUMP_FALSE_S1 : ST_STENCIL_JUMP_FALSE_S0;
        return 1;
    }
    case 240: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = 0; ins->stencil_id = in_tos ? ST_STENCIL_POP_STORE_IVAR_U8_S1 : ST_STENCIL_POP_STORE_IVAR_U8_S0; return 1;
    case 242: {
        int32_t fp_off = llvmir_temp_fp_off(bc[pc + 1], num_args);
        ins->byte_len = 2; ins->imm0 = fp_off; ins->out_tos = 0;
        ins->stencil_id = llvmir_stencil_pop_store_temp(fp_off, in_tos);
        return 1;
    }
    case 243: ins->byte_len = 2; ins->imm0 = bc[pc + 1]; ins->out_tos = in_tos; ins->stencil_id = in_tos ? ST_STENCIL_STORE_IVAR_U8_S1 : ST_STENCIL_STORE_IVAR_U8_S0; return 1;
    case 245: {
        int32_t fp_off = llvmir_temp_fp_off(bc[pc + 1], num_args);
        ins->byte_len = 2; ins->imm0 = fp_off; ins->out_tos = in_tos;
        ins->stencil_id = llvmir_stencil_store_temp(fp_off, in_tos);
        return 1;
    }
    case 248:
        if (pc == 0U && pc + 2U < bc_len) {
            uint32_t pidx = (uint32_t)bc[pc + 1U] | ((uint32_t)bc[pc + 2U] << 8);
            if (pidx == 198U || pidx == 199U) {
                ins->byte_len = 3; ins->out_tos = in_tos;
                ins->stencil_id = in_tos ? ST_STENCIL_EXT_NOP_S1 : ST_STENCIL_EXT_NOP_S0;
                return 1;
            }
        }
        return 0;
    case 249:
        ins->byte_len = 3; ins->imm0 = bc[pc + 1]; ins->imm1 = bc[pc + 2]; ins->out_tos = 1;
        ins->stencil_id = in_tos ? ST_STENCIL_PUSH_FULL_CLOSURE_S1 : ST_STENCIL_PUSH_FULL_CLOSURE_S0;
        return 1;
    case 251:
        ins->byte_len = 3;
        ins->imm0 = llvmir_temp_fp_off(bc[pc + 2], num_args);
        ins->imm1 = (int32_t)(8U + (uint32_t)bc[pc + 1] * 8U);
        ins->out_tos = 1;
        ins->stencil_id = in_tos ? ST_STENCIL_PUSH_REMOTE_TEMP_FP_S1 : ST_STENCIL_PUSH_REMOTE_TEMP_FP_S0;
        return 1;
    case 252:
        ins->byte_len = 3;
        ins->imm0 = llvmir_temp_fp_off(bc[pc + 2], num_args);
        ins->imm1 = (int32_t)(8U + (uint32_t)bc[pc + 1] * 8U);
        ins->out_tos = in_tos;
        ins->stencil_id = in_tos ? ST_STENCIL_STORE_REMOTE_TEMP_FP_S1 : ST_STENCIL_STORE_REMOTE_TEMP_FP_S0;
        return 1;
    case 253:
        ins->byte_len = 3;
        ins->imm0 = llvmir_temp_fp_off(bc[pc + 2], num_args);
        ins->imm1 = (int32_t)(8U + (uint32_t)bc[pc + 1] * 8U);
        ins->out_tos = 0;
        ins->stencil_id = in_tos ? ST_STENCIL_POP_STORE_REMOTE_TEMP_FP_S1 : ST_STENCIL_POP_STORE_REMOTE_TEMP_FP_S0;
        return 1;
    default:
        break;
    }

    /* Literal sends 128..175 -> 2-way PIC! */
    if (op >= 128U && op <= 175U) {
        uint32_t na = (op - 128U) >> 4;
        uint32_t lidx = op & 15U;
        ins->byte_len = 1; ins->out_tos = 1; ins->is_send = 1; ins->uses_pic = 1;
        ins->pic_bc_off = (uint16_t)pc; ins->pic_nargs = (uint8_t)na; ins->pic_is_super = 0U;
        ins->lit_off = 16U + lidx * 8U;
        if (na == 0U) ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_0_S1 : ST_STENCIL_SEND_PIC_0_S0;
        else if (na == 1U) ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_1_S1 : ST_STENCIL_SEND_PIC_1_S0;
        else ins->stencil_id = in_tos ? ST_STENCIL_SEND_PIC_2_S1 : ST_STENCIL_SEND_PIC_2_S0;
        return 1;
    }
    /* Short jumps 176..199 */
    if (op >= 176U && op <= 183U) {
        uint32_t tgt = pc + 1U + (op - 176U) + 1U;
        if (tgt >= bc_len) return 0;
        ins->byte_len = 1;
        if (bc[tgt] == 92U || bc[tgt] == 94U) {
            ins->is_return = 1; ins->out_tos = 0; ins->target_pc = (uint16_t)tgt;
            ins->stencil_id = (bc[tgt] == 92U && is_block)
                ? llvmir_stencil_return_nlr(92U, in_tos)
                : llvmir_stencil_return(bc[tgt], num_args, in_tos);
            return 1;
        }
        ins->has_target = 1; ins->is_uncond_jump = 1;
        ins->target_pc = (uint16_t)tgt; ins->out_tos = in_tos;
        ins->stencil_id = in_tos ? ST_STENCIL_JUMP_FWD_S1 : ST_STENCIL_JUMP_FWD_S0;
        return 1;
    }
    if (op >= 184U && op <= 191U) {
        uint32_t tgt = pc + 1U + (op - 184U) + 1U;
        if (tgt >= bc_len) return 0;
        ins->byte_len = 1; ins->has_target = 1; ins->target_pc = (uint16_t)tgt; ins->out_tos = 0;
        ins->stencil_id = in_tos ? ST_STENCIL_JUMP_TRUE_S1 : ST_STENCIL_JUMP_TRUE_S0;
        return 1;
    }
    if (op >= 192U && op <= 199U) {
        uint32_t tgt = pc + 1U + (op - 192U) + 1U;
        if (tgt >= bc_len) return 0;
        ins->byte_len = 1; ins->has_target = 1; ins->target_pc = (uint16_t)tgt; ins->out_tos = 0;
        ins->stencil_id = in_tos ? ST_STENCIL_JUMP_FALSE_S1 : ST_STENCIL_JUMP_FALSE_S0;
        return 1;
    }
    /* Short popStoreIvar 200..207 */
    if (op >= 200U && op <= 207U) {
        static const uint16_t s0[8] = {
            ST_STENCIL_POP_STORE_IVAR_0_S0, ST_STENCIL_POP_STORE_IVAR_1_S0,
            ST_STENCIL_POP_STORE_IVAR_2_S0, ST_STENCIL_POP_STORE_IVAR_3_S0,
            ST_STENCIL_POP_STORE_IVAR_4_S0, ST_STENCIL_POP_STORE_IVAR_5_S0,
            ST_STENCIL_POP_STORE_IVAR_6_S0, ST_STENCIL_POP_STORE_IVAR_7_S0,
        };
        static const uint16_t s1[8] = {
            ST_STENCIL_POP_STORE_IVAR_0_S1, ST_STENCIL_POP_STORE_IVAR_1_S1,
            ST_STENCIL_POP_STORE_IVAR_2_S1, ST_STENCIL_POP_STORE_IVAR_3_S1,
            ST_STENCIL_POP_STORE_IVAR_4_S1, ST_STENCIL_POP_STORE_IVAR_5_S1,
            ST_STENCIL_POP_STORE_IVAR_6_S1, ST_STENCIL_POP_STORE_IVAR_7_S1,
        };
        ins->byte_len = 1; ins->out_tos = 0;
        ins->stencil_id = in_tos ? s1[op - 200U] : s0[op - 200U];
        return 1;
    }
    /* Short popStoreTemp 208..215 */
    if (op >= 208U && op <= 215U) {
        int32_t fp_off = llvmir_temp_fp_off(op - 208U, num_args);
        ins->byte_len = 1; ins->imm0 = fp_off; ins->out_tos = 0;
        ins->stencil_id = llvmir_stencil_pop_store_temp(fp_off, in_tos);
        return 1;
    }

    /* Cold non-jump bytecodes (e.g. popStoreLitVar 241, storeLitVar 244):
     * emit cold fallback stencil to Pass 1 so the rest of the method still compiles! */
    if (op == 241U || op == 244U) {
        ins->byte_len = 2;
        ins->out_tos = 0;
        ins->is_cold_fallback = 1;
        ins->stencil_id = in_tos ? ST_STENCIL_JIT_COLD_FALLBACK_S1 : ST_STENCIL_JIT_COLD_FALLBACK_S0;
        return 1;
    }

    return 0; /* Unsupported/extended bytecode (e.g. extA, callPrimitive) -> run in Pass 1 */
}

/* Allocate aligned bytes from the RW data slab */
static void *
llvmir_data_alloc(uint32_t bytes, uint32_t align)
{
    uint32_t off = (g_jit_data_used + (align - 1U)) & ~(align - 1U);
    if (off + bytes > LLVMIR_JIT_DATA_BYTES) return NULL;
    g_jit_data_used = off + bytes;
    return g_jit_data_base + off;
}

static uint32_t *
llvmir_pool_find_or_add_u32(uint32_t *pool, uint32_t *len, uint32_t cap, uint32_t val)
{
    for (uint32_t i = 0; i < *len; i++) {
        if (pool[i] == val) return &pool[i];
    }
    if (*len >= cap) return NULL;
    uint32_t idx = (*len)++;
    pool[idx] = val;
    return &pool[idx];
}

static LLVMIRJitMethod *
llvmir_jit_compile_method(Oop m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (!OOP_IS_PTR(m)) return NULL;
    uint32_t hdr = *(uint32_t *)(uintptr_t)m;
    uint32_t fmt = (hdr >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < SPUR_FMT_FIRST_METHOD) return NULL;

    uint32_t jhints = llvmir_jit_method_hints(m);
    if ((jhints & LLVMIR_JIT_HINT_NEVER) != 0U) {
        g_jit_stat_hint_never++;
        return NULL;
    }

    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8);
    if (hd & SPUR_METHOD_HAS_PRIM_FLAG) {
        /* Allow marker primitives 198 (ensure:/ifCurtailed:) and 199 (on:do:) whose
         * primitive is a no-op (pf == NULL) and execute straight through after callPrimitive! */
        uint64_t ns_c = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
        if (ns_c == 255ULL) ns_c = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
        uint64_t tot_c = 8ULL + ns_c * 8ULL - (uint64_t)(fmt & 7U);
        uint32_t bcs_c = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
        if ((uint64_t)bcs_c + 3ULL > tot_c) return NULL;
        const uint8_t *bc_chk = (const uint8_t *)(uintptr_t)m + bcs_c;
        uint32_t pidx = (bc_chk[0] == 248U) ? ((uint32_t)bc_chk[1] | ((uint32_t)bc_chk[2] << 8)) : 0U;
        if (pidx != 198U && pidx != 199U) return NULL;
    }

    LLVMIRJitMethod *existing = llvmir_jit_find_method(m);
    if (existing) return existing;

#ifdef LLVM_IR_AOT
    /* Keep pinned Pass 3 AOT methods on AOT in Hybrid mode!
     * LLVMIR_AOT_PIN=auto (default): pin when flags bit 3 (8U) is set (M7 selective pinning).
     * LLVMIR_AOT_PIN=m6:             pin when flags bit 1 (2U) is set (M6 behavior for ablation).
     * LLVMIR_AOT_PIN=none:           never pin due to AOT flags (pure ablation). */
    {
        int32_t aidx = llvmir_aot_lookup_index(m);
        if (aidx >= 0) {
            const LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
            if (as->state == LLVMIR_AOT_SLOT_LIVE) {
                g_jit_stat_aot_pin_declines++;
                return NULL;
            }
            uint8_t pin_mode = llvmir_jit_get_aot_pin_mode();
            uint32_t pin_mask = (pin_mode == 0U) ? 8U : ((pin_mode == 1U) ? 2U : 0U);
            if (pin_mask != 0U && (as->e.flags & pin_mask) != 0U) {
                g_jit_stat_aot_pin_declines++;
                return NULL;
            }
        }
    }
#endif

    if (g_jit_arena_disabled) return NULL;
    llvmir_jit_init_arena();
    if (!g_jit_code_base) return NULL;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    /* Compute object byte length and bytecode start offset */
    uint64_t nslots = (uint64_t)*(uint8_t *)((char *)(uintptr_t)m + 7);
    if (nslots == 255ULL) {
        nslots = (*(uint64_t *)((char *)(uintptr_t)m - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    uint64_t total_obj_bytes = 8ULL + nslots * 8ULL - (uint64_t)(fmt & 7U);
    uint32_t bc_start = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    if (bc_start >= total_obj_bytes) { g_jit_stat_declined++; llvmir_jit_prof_record_decline("bc_start", 0); return NULL; }
    uint32_t max_len = (uint32_t)(total_obj_bytes - bc_start);
    if (max_len == 0U || max_len > LLVMIR_JIT_MAX_BC) { g_jit_stat_declined++; llvmir_jit_prof_record_decline("max_bc", max_len); return NULL; }

    const uint8_t *bc = (const uint8_t *)(uintptr_t)m + bc_start;
    uint32_t num_args = (uint32_t)((hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    uint32_t num_lits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);

    /* Pass 1: Cogit-style endPC discovery + jump-target map */
    uint8_t is_target[LLVMIR_JIT_MAX_BC];
    uint8_t is_back_target[LLVMIR_JIT_MAX_BC];
    uint8_t valid_pc[LLVMIR_JIT_MAX_BC];
    memset(is_target, 0, max_len);
    memset(is_back_target, 0, max_len);
    memset(valid_pc, 0, max_len);

    uint32_t bc_len = 0;
    uint32_t latest_cont = 0;
    int has_block_ret = 0;
    for (uint32_t pc = 0; pc < max_len; ) {
        valid_pc[pc] = 1U;
        uint8_t op = bc[pc];
        if (op == 93U || op == 94U) has_block_ret = 1;
        LLVMIRExtSend snd;
        if (op >= 224U && llvmir_decode_ext_send(bc, max_len, pc, &snd)) { /* [extA] [extB] send/superSend */
            pc += snd.byte_len;
            continue;
        }
        if (op == 224U) { /* extA: extends literal/ivar/send/closure index of next bytecode */
            if (pc + 3U >= max_len) { g_jit_stat_declined++; llvmir_jit_prof_record_decline("extA_len", op); return NULL; }
            uint8_t op2 = bc[pc + 2U];
            if (op2 == 226U || op2 == 227U || op2 == 228U || op2 == 233U
                || op2 == 240U || op2 == 243U) {
                pc += 4U;
                continue;
            }
            if (op2 == 249U && pc + 4U < max_len) {
                pc += 5U;
                continue;
            }
            g_jit_stat_declined++; llvmir_jit_prof_record_decline("extA", op2); return NULL;
        }
        if (op == 225U) { /* extB */
            if (pc + 3U >= max_len) { g_jit_stat_declined++; llvmir_jit_prof_record_decline("extB_len", op); return NULL; }
            uint8_t op2 = bc[pc + 2U];
            if (op2 == 237U || op2 == 238U || op2 == 239U) {
                int32_t delta = (int32_t)bc[pc + 3U] + ((int32_t)(int8_t)bc[pc + 1U] * 256);
                int32_t tgt = (int32_t)(pc + 4U) + delta;
                if (tgt < 0 || (uint32_t)tgt >= max_len) { g_jit_stat_declined++; llvmir_jit_prof_record_decline("extB_tgt", op2); return NULL; }
                is_target[tgt] = 1U;
                if ((uint32_t)tgt <= pc) is_back_target[tgt] = 1U;
                if ((uint32_t)tgt > latest_cont) latest_cont = (uint32_t)tgt;
                pc += 4U;
                continue;
            }
            if (op2 == 232U) {
                pc += 4U;
                continue;
            }
            g_jit_stat_declined++; llvmir_jit_prof_record_decline("extB_op2", op2); return NULL;
        }
        uint32_t len = llvmir_sista_op_len(op);
        if (pc + len > max_len) { g_jit_stat_declined++; return NULL; }

        if (op >= 88U && op <= 94U && pc >= latest_cont) {
            bc_len = pc + 1U;
            break;
        }
        if (op >= 176U && op <= 199U) {
            uint32_t tgt = pc + 1U + (op & 7U) + 1U;
            if (tgt >= max_len) { g_jit_stat_declined++; return NULL; }
            is_target[tgt] = 1U;
            if (tgt > latest_cont) latest_cont = tgt;
        } else if (op >= 237U && op <= 239U) {
            uint32_t tgt = pc + 2U + bc[pc + 1U];
            if (tgt >= max_len) { g_jit_stat_declined++; return NULL; }
            is_target[tgt] = 1U;
            if (tgt > latest_cont) latest_cont = tgt;
        }
        pc += len;
    }
    if (bc_len == 0U || bc_len > LLVMIR_JIT_MAX_BC || bc_start + bc_len > 65535U) { g_jit_stat_declined++; return NULL; }

    /* Verify every jump target falls on a valid bytecode boundary */
    for (uint32_t pc = 0; pc < bc_len; pc++) {
        if (is_target[pc] && !valid_pc[pc]) { g_jit_stat_declined++; return NULL; }
    }

    /* Detect CompiledBlock (last literal is enclosing CompiledCode, or has op 93/94) */
    int is_block = has_block_ret;
    if (!is_block && num_lits > 0U) {
        Oop last_lit = *(Oop *)((char *)(uintptr_t)m + 8U + (size_t)num_lits * 8U);
        while (OOP_IS_PTR(last_lit)
               && ((*(uint32_t *)(uintptr_t)last_lit) & SPUR_CLASS_INDEX_MASK) == SPUR_FWD_PUN) {
            last_lit = *(Oop *)((char *)(uintptr_t)last_lit + 8U);
        }
        if (OOP_IS_PTR(last_lit)
            && (((*(uint32_t *)(uintptr_t)last_lit) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) >= SPUR_FMT_FIRST_METHOD) {
            is_block = 1;
        }
    }

    /* Pass 2: Sound TOS=0/1 CFG dataflow + stencil selection + fusion */
    int8_t tos_at[LLVMIR_JIT_MAX_BC];
    memset(tos_at, -1, bc_len);
    tos_at[0] = 0;
    for (uint32_t pc = 0; pc < bc_len; pc++) {
        if (is_back_target[pc]) tos_at[pc] = 0;
    }

    LLVMIRJitInsn insns[LLVMIR_JIT_MAX_INSNS];
    uint32_t n_insns = 0;
    int converged = 0;

    for (int iter = 0; iter < 16; iter++) {
        int changed = 0;
        n_insns = 0;
        for (uint32_t pc = 0; pc < bc_len; ) {
            if (n_insns >= LLVMIR_JIT_MAX_INSNS) { g_jit_stat_declined++; return NULL; }
            uint8_t in_s = (tos_at[pc] >= 0) ? (uint8_t)tos_at[pc] : 0U;
            LLVMIRJitInsn *ins = &insns[n_insns++];
            if (!llvmir_choose_stencil(m, num_args, num_lits, bc, bc_len, pc, in_s, is_target, is_block, ins)) {
                g_jit_stat_declined++; llvmir_jit_prof_record_decline("choose_op", bc[pc]); return NULL;
            }
            uint32_t next_pc = pc + ins->byte_len;
            if (ins->has_target) {
                uint8_t tgt_out = ins->out_tos;
                if (ins->is_uncond_jump && tos_at[ins->target_pc] == 0 && tgt_out == 1U) {
                    /* Will use flush-on-jump stencil */
                } else if (tos_at[ins->target_pc] < 0) {
                    tos_at[ins->target_pc] = (int8_t)tgt_out;
                    changed = 1;
                } else if (tos_at[ins->target_pc] != (int8_t)tgt_out) {
                    if (tos_at[ins->target_pc] != 0) {
                        tos_at[ins->target_pc] = 0;
                        changed = 1;
                    }
                }
            }
            int falls_through = (!ins->is_uncond_jump && !ins->is_return && !ins->is_cold_fallback);
            if (falls_through && next_pc < bc_len) {
                if (tos_at[next_pc] < 0) {
                    tos_at[next_pc] = (int8_t)ins->out_tos;
                    changed = 1;
                } else if (tos_at[next_pc] != (int8_t)ins->out_tos) {
                    if (tos_at[next_pc] != 0) {
                        tos_at[next_pc] = 0;
                        changed = 1;
                    }
                }
            }
            pc = next_pc;
        }
        if (!changed) { converged = 1; break; }
    }
    if (!converged) { g_jit_stat_declined++; return NULL; }

    /* Finalize flush edges & compute exact code layout */
    uint32_t pc_to_code_off[LLVMIR_JIT_MAX_BC];
    uint8_t  pc_has_code[LLVMIR_JIT_MAX_BC];
    memset(pc_has_code, 0, bc_len);

    const uint16_t flush_st_id = ST_STENCIL_JIT_FLUSH_TOS_S1;
    if (llvmir_stencils[flush_st_id].num_relocs != 0) { g_jit_stat_declined++; return NULL; }
    const uint32_t flush_sz = llvmir_stencils[flush_st_id].size;
    /* Select specialized Entry-1 callee prologue + cold overflow companion */
    uint32_t num_temps = (uint32_t)((hd >> SPUR_METHOD_TEMP_SHIFT) & 63ULL);
    uint32_t num_nils = (num_temps > num_args) ? (num_temps - num_args) : 0U;
    uint16_t pro_st_id = llvmir_stencil_prologue(num_args, num_nils);
    const LLVMIRStencilDesc *pro_sd = &llvmir_stencils[pro_st_id];
    uint16_t pro_cold_id = pro_sd->cold_companion;
    if (pro_cold_id >= ST_COUNT) { g_jit_stat_declined++; return NULL; }
    const LLVMIRStencilDesc *pro_cold_sd = &llvmir_stencils[pro_cold_id];
    uint32_t pro_size = pro_sd->size;
    uint32_t pro_cold_size = pro_cold_sd->size;

    /* Entry-1 push_rcvr skip: if PC 0 is `push_rcvr` (76) and not a jump target,
     * Entry 1 (`jit_entry`) keeps %r14 = rcvr live and falls straight into insns[1],
     * eliminating the store-to-load stall on FoxIFReceiver! Entry 0 (`jm->code`)
     * runs `push_rcvr_s0` + `jmp insns[1]` for Pass 1 / OSR entries. */
    const LLVMIRStencilDesc *pr0_sd = &llvmir_stencils[ST_STENCIL_PUSH_RCVR_S0];
    int skip_push_rcvr = (n_insns >= 2U && insns[0].pc == 0U && bc[0] == 76U
                          && insns[0].byte_len == 1U && insns[0].out_tos == 1U
                          && !is_target[0] && pr0_sd->num_relocs == 0U
                          && tos_at[1] == 1);

    uint32_t total_code = 0;
    uint32_t pro_code_off = 0;
    uint32_t pro_pre_pad = 0;
    uint32_t base_mod32 = 0;
    uint16_t num_pics = 0;
    uint16_t num_pcs = 0;

#ifdef LLVMIR_JIT_AARCH64
#define LLVMIR_SKIP_JMP_SIZE 4U
#else
#define LLVMIR_SKIP_JMP_SIZE 5U
#endif
    if (skip_push_rcvr) {
        /* Layout relative to jm->code: [push_rcvr_s0 + jmp + pad] [jit_entry: pro_sd] [insns[1..]] [cold] */
        insns[0].code_off = 0;
        insns[0].code_end = pr0_sd->size;
        insns[0].total_end = pr0_sd->size + LLVMIR_SKIP_JMP_SIZE;
        insns[0].cold_stencil_id = 0xFFFFU;
        pc_to_code_off[0] = 0;
        pc_has_code[0] = 1U;
        num_pcs++; /* entry PC 0 */
        uint32_t raw_pro = pr0_sd->size + LLVMIR_SKIP_JMP_SIZE;
        pro_code_off = raw_pro + llvmir_jcc_pad(raw_pro, pro_sd->jcc_bad_mask, 24U);
        total_code = pro_code_off + pro_size;
        base_mod32 = 0U;
    } else {
        /* alloc_base is 32-byte aligned; ensure BOTH jit_entry avoids JCC erratum
         * AND code_dst (alloc_base + pro_pre_pad + pro_size) is 4-byte aligned so bits 0..1
         * of code_dst are ALWAYS 0 (bit 0 = CompiledBlock tag, bit 1 = zero_nils tag!). */
        pro_pre_pad = llvmir_jcc_pad(0U, pro_sd->jcc_bad_mask, 24U);
        while (pro_pre_pad < 32U
               && (((pro_pre_pad + pro_size) & 3U)
                   || ((pro_sd->jcc_bad_mask >> (pro_pre_pad & 31U)) & 1U))) {
            pro_pre_pad++;
        }
        while ((pro_pre_pad + pro_size) & 3U) {
            pro_pre_pad++;
        }
        base_mod32 = (pro_pre_pad + pro_size) & 31U;
    }

    for (uint32_t i = skip_push_rcvr ? 1U : 0U; i < n_insns; i++) {
        LLVMIRJitInsn *ins = &insns[i];
        /* Upgrade 0-arg PIC send to 32-byte known-SmallInt fast path when previous
         * straight-line stencil mathematically guarantees SmallInt in TOS (%r14)! */
        if (ins->stencil_id == ST_STENCIL_SEND_PIC_0_S1
            && i > 0U && !is_target[ins->pc]) {
            const LLVMIRJitInsn *prev = &insns[i - 1U];
            if (!prev->is_uncond_jump && !prev->is_return && !prev->is_cold_fallback
                && !prev->need_post_flush
                && llvmir_stencil_guarantees_smi_tos(prev->stencil_id)) {
                ins->stencil_id = ST_STENCIL_SEND_PIC_0_SMI_S1;
            }
        }
        /* Upgrade jump_fwd_s1 to jump_fwd_flush_s1 if target expects TOS=0 */
        if (ins->is_uncond_jump && !ins->is_back_jump && ins->in_tos == 1U && tos_at[ins->target_pc] == 0) {
            ins->stencil_id = ST_STENCIL_JUMP_FWD_FLUSH_S1;
            ins->out_tos = 0U;
        }
        /* Check if fallthrough needs TOS flush before next_pc expecting TOS=0 */
        uint32_t next_pc = (uint32_t)ins->pc + ins->byte_len;
        int falls_through = (!ins->is_uncond_jump && !ins->is_return && !ins->is_cold_fallback);
        if (falls_through && next_pc < bc_len && ins->out_tos == 1U && tos_at[next_pc] == 0) {
            ins->need_post_flush = 1U;
        }
        if (ins->uses_pic) {
            ins->pic_idx = num_pics++;
        }
        ins->cold_stencil_id = llvmir_cold_companion(ins->stencil_id);

        const LLVMIRStencilDesc *sd = &llvmir_stencils[ins->stencil_id];
        /* Intel Skylake/Cascade Lake 32-byte JCC erratum mitigation: emit minimal
         * multi-byte NOPs before hot branch/call/ret stencils that would cross/end on mod32==0. */
        uint32_t pad = llvmir_jcc_pad(base_mod32 + total_code, sd->jcc_bad_mask, 24U);
        ins->pre_pad = (uint8_t)pad;
        total_code += pad;
        ins->code_off = total_code;
        pc_to_code_off[ins->pc] = total_code;
        pc_has_code[ins->pc] = 1U;
        total_code += sd->size;
        ins->code_end = total_code;
        if (ins->need_post_flush) {
            total_code += flush_sz;
        }
        ins->total_end = total_code;

        /* Count PC map entries (entry PC 0, back-edge targets, and send resume points) */
        if (ins->pc == 0 || is_back_target[ins->pc]) num_pcs++;
        if (ins->is_send) num_pcs++;
        if (ins->resume_stencil_id != 0xFFFFU) {
            num_pcs++;
            if (ins->stencil_id == ST_STENCIL_FUSED_LT_TEMP_JFALSE_S1
                || ins->stencil_id == ST_STENCIL_FUSED_LE_TEMP_JFALSE_S1
                || ins->stencil_id == ST_STENCIL_FUSED_LT_IMM_JFALSE_S0
                || ins->stencil_id == ST_STENCIL_FUSED_LT_IMM_JFALSE_S1
                || ins->stencil_id == ST_STENCIL_FUSED_LE_IMM_JFALSE_S0
                || ins->stencil_id == ST_STENCIL_FUSED_LE_IMM_JFALSE_S1) {
                /* Their cold companions name the comparison bytecode: byte offset from the method oop */
                ins->imm1 = (int32_t)(bc_start + ins->cmp_pc);
            }
        }
    }

    /* `x + 1` with a Float x adds in C: let it come back here, unless the next stencil was
     * specialized above on a SmallInteger result. */
    for (uint32_t i = skip_push_rcvr ? 1U : 0U; i < n_insns; i++) {
        LLVMIRJitInsn *ins = &insns[i];
        if (ins->byte_len > 1U && ins->out_tos == 1U && !ins->is_send
            && llvmir_stencil_is_fused_add_imm(ins->stencil_id)
            && !(i + 1U < n_insns && insns[i + 1U].stencil_id == ST_STENCIL_SEND_PIC_0_SMI_S1)) {
            ins->is_send = 1U;
            num_pcs++;
        }
    }

    /* Lay out cold tail immediately after hot body (offsets relative to jm->code) */
    uint32_t hot_body_bytes = total_code;
    uint32_t pro_cold_off = total_code;
    total_code += pro_cold_size;
    for (uint32_t i = skip_push_rcvr ? 1U : 0U; i < n_insns; i++) {
        if (insns[i].cold_stencil_id != 0xFFFFU) {
            insns[i].cold_off = total_code;
            total_code += llvmir_stencils[insns[i].cold_stencil_id].size;
        }
        if (insns[i].resume_stencil_id != 0xFFFFU) {
            insns[i].resume_off = total_code;
            total_code += llvmir_stencils[insns[i].resume_stencil_id].size;
        }
    }
    uint32_t total_cold = total_code - hot_body_bytes;

    /* Verify every jump target maps to a compiled instruction start & code size fits uint16_t */
    if (total_code > 65535U) { g_jit_stat_declined++; return NULL; }
    for (uint32_t i = 0; i < n_insns; i++) {
        if (insns[i].has_target && !pc_has_code[insns[i].target_pc]) {
            g_jit_stat_declined++; return NULL;
        }
    }

    uint32_t total_alloc_code = skip_push_rcvr ? total_code : (pro_pre_pad + pro_size + total_code);
    uint32_t hot_alloc_bytes  = skip_push_rcvr ? hot_body_bytes : (pro_pre_pad + pro_size + hot_body_bytes);

    /* Check arena space; if full, reset arena cleanly (zero live JIT frames on C stack!) */
#ifdef LLVMIR_JIT_AARCH64
    uint32_t u32_cap = n_insns * 4U + 32U;
#else
    uint32_t u32_cap = 32U;
#endif
    uint32_t u32_alloc_bytes = (u32_cap * (uint32_t)sizeof(uint32_t) + 7U) & ~7U;
    uint32_t code_aligned = (total_alloc_code + 31U) & ~31U;
    uint32_t est_data = (uint32_t)num_pics * (sizeof(LLVMIRPic) + sizeof(LLVMIRJitPicMeta))
                      + u32_alloc_bytes
                      + (uint32_t)num_pcs * sizeof(LLVMIRJitPcEntry) + 256U;
    if (code_aligned > g_jit_code_limit || est_data > LLVMIR_JIT_DATA_BYTES) {
        g_jit_stat_declined++; return NULL; /* never fits: do not flush for it */
    }
    if (g_jit_num_methods >= LLVMIR_JIT_MAX_METHODS
        || g_jit_code_used + code_aligned > g_jit_code_limit
        || g_jit_data_used + est_data > LLVMIR_JIT_DATA_BYTES) {
        llvmir_jit_flush_all_impl(0);
    }

    /* Allocate RW data pool structures (u32_pool LAST so unused slack is reclaimed cleanly!) */
    uint32_t saved_data_used = g_jit_data_used;
    LLVMIRPic *pics = num_pics ? (LLVMIRPic *)llvmir_data_alloc(num_pics * sizeof(LLVMIRPic), 64U) : NULL;
    LLVMIRJitPicMeta *pic_meta = num_pics ? (LLVMIRJitPicMeta *)llvmir_data_alloc(num_pics * sizeof(LLVMIRJitPicMeta), 8U) : NULL;
    LLVMIRJitPcEntry *pcs = num_pcs ? (LLVMIRJitPcEntry *)llvmir_data_alloc(num_pcs * sizeof(LLVMIRJitPcEntry), 8U) : NULL;
    uint32_t  *u32_pool = (uint32_t *)llvmir_data_alloc(u32_alloc_bytes, 8U);
    if ((num_pics && (!pics || !pic_meta)) || (num_pcs && !pcs) || !u32_pool) {
        g_jit_data_used = saved_data_used;
        g_jit_stat_declined++; return NULL;
    }
    if (num_pics) {
        memset(pics, 0, num_pics * sizeof(LLVMIRPic));
        memset(pic_meta, 0, num_pics * sizeof(LLVMIRJitPicMeta));
        for (uint32_t i = skip_push_rcvr ? 1U : 0U; i < n_insns; i++) {
            const LLVMIRJitInsn *ins = &insns[i];
            if (ins->uses_pic && ins->pic_idx < num_pics) {
                LLVMIRJitPicMeta *pm = &pic_meta[ins->pic_idx];
                pm->bc_off = ins->pic_bc_off;
                pm->nargs  = ins->pic_nargs;
                pm->flags  = ins->pic_is_super ? LLVMIR_PIC_META_IS_SUPER : 0U;
                pm->state  = LLVMIR_PIC_STATE_EMPTY;
            }
        }
    }
    uint32_t u32_len = 0;

    /* Temporarily unseal ONLY the page(s) spanning [alloc_base, alloc_base + total_alloc_code) */
    uint8_t *alloc_base = g_jit_code_base + g_jit_code_used;
    uint8_t *code_dst   = skip_push_rcvr ? alloc_base : (alloc_base + pro_pre_pad + pro_size);
    uint8_t *jit_entry  = skip_push_rcvr ? (alloc_base + pro_code_off) : (alloc_base + pro_pre_pad);
    uintptr_t p_start = (uintptr_t)alloc_base & ~(g_jit_page_size - 1U);
    uintptr_t p_end   = ((uintptr_t)(alloc_base + total_alloc_code) + g_jit_page_size - 1U) & ~(g_jit_page_size - 1U);
    size_t    p_len   = (size_t)(p_end - p_start);
    if (!llvmir_jit_begin_code_write((void *)p_start, p_len)) {
        g_jit_data_used = saved_data_used;
        g_jit_stat_declined++; return NULL;
    }

    int patch_ok = 1;
    if (skip_push_rcvr) {
        /* Entry 0: `push_rcvr_s0; jmp insns[1]` -> jumps over padding + Entry-1 prologue into insns[1]! */
        uint8_t *code_w = llvmir_jit_wptr(code_dst);
        memcpy(code_w, pr0_sd->code, pr0_sd->size);
#ifdef LLVMIR_JIT_AARCH64
        int32_t skip_disp = (int32_t)insns[1].code_off - (int32_t)pr0_sd->size;
        uint32_t b_insn = 0x14000000U | (((uint32_t)(skip_disp >> 2)) & 0x03FFFFFFU);
        memcpy(code_w + pr0_sd->size, &b_insn, sizeof(b_insn));
#else
        code_w[pr0_sd->size] = 0xE9U;
        int32_t skip_disp = (int32_t)(insns[1].code_off - (pr0_sd->size + 5U));
        memcpy(code_w + pr0_sd->size + 1U, &skip_disp, sizeof(skip_disp));
        if (pro_code_off > pr0_sd->size + 5U) {
            llvmir_emit_x64_nops(code_w + pr0_sd->size + 5U, pro_code_off - (pr0_sd->size + 5U));
        }
#endif
    } else if (pro_pre_pad > 0U) {
#if defined(LLVMIR_JIT_AARCH64)
        /* AArch64 stencils are 4-byte aligned and never emit x86 NOP padding;
         * abort cleanly via patch_ok so llvmir_jit_end_code_write & rollback run. */
        patch_ok = 0;
#else
        llvmir_emit_x64_nops(llvmir_jit_wptr(alloc_base), pro_pre_pad);
#endif
    }

    /* Emit & patch Entry-1 specialized callee prologue + its cold overflow tail */
    if (patch_ok) {
        LLVMIRJitInsn pro_ins;
        memset(&pro_ins, 0, sizeof(pro_ins));
        pro_ins.pc       = 0;
        pro_ins.imm0     = (int32_t)(1U | (num_args << 8));
        pro_ins.imm1     = (int32_t)num_nils;
        pro_ins.code_end = skip_push_rcvr ? insns[1].code_off : insns[0].code_off;
        pro_ins.cold_stencil_id = pro_cold_id;
        pro_ins.cold_off = pro_cold_off;
        if (!llvmir_patch_stencil(jit_entry, code_dst, pro_sd, &pro_ins, bc_start,
                                  pc_to_code_off, pics, u32_pool, &u32_len, u32_cap)
            || !llvmir_patch_stencil(code_dst + pro_cold_off, code_dst, pro_cold_sd, &pro_ins, bc_start,
                                     pc_to_code_off, pics, u32_pool, &u32_len, u32_cap)) {
            patch_ok = 0;
        }
    }

    /* Pass 3: Copy hot body stencils + cold companion stencils & patch all relocations */
    for (uint32_t i = skip_push_rcvr ? 1U : 0U; patch_ok && i < n_insns; i++) {
        const LLVMIRJitInsn *ins = &insns[i];
        const LLVMIRStencilDesc *sd = &llvmir_stencils[ins->stencil_id];
        if (ins->pre_pad > 0U) {
#if defined(LLVMIR_JIT_AARCH64)
            patch_ok = 0;
            break;
#else
            llvmir_emit_x64_nops(llvmir_jit_wptr(code_dst + ins->code_off - ins->pre_pad), ins->pre_pad);
#endif
        }
        if (!llvmir_patch_stencil(code_dst + ins->code_off, code_dst, sd, ins, bc_start,
                                  pc_to_code_off, pics, u32_pool, &u32_len, u32_cap)) {
            patch_ok = 0;
            break;
        }
        if (ins->cold_stencil_id != 0xFFFFU) {
            const LLVMIRStencilDesc *csd = &llvmir_stencils[ins->cold_stencil_id];
            if (!llvmir_patch_stencil(code_dst + ins->cold_off, code_dst, csd, ins, bc_start,
                                      pc_to_code_off, pics, u32_pool, &u32_len, u32_cap)) {
                patch_ok = 0;
                break;
            }
        }
        if (ins->resume_stencil_id != 0xFFFFU) {
            LLVMIRJitInsn jmp = *ins; /* same target and fallthrough, but at the jump bytecode */
            jmp.pc = (uint16_t)(ins->cmp_pc + 1U);
            jmp.byte_len = (uint16_t)(ins->pc + ins->byte_len - jmp.pc);
            if (!llvmir_patch_stencil(code_dst + ins->resume_off, code_dst,
                                      &llvmir_stencils[ins->resume_stencil_id], &jmp, bc_start,
                                      pc_to_code_off, pics, u32_pool, &u32_len, u32_cap)) {
                patch_ok = 0;
                break;
            }
        }
        if (ins->need_post_flush) {
            const LLVMIRStencilDesc *fsd = &llvmir_stencils[flush_st_id];
            memcpy(llvmir_jit_wptr(code_dst + ins->code_end), fsd->code, fsd->size);
        }
    }

    if (!patch_ok) {
        if (!llvmir_jit_end_code_write((void *)p_start, p_len, alloc_base, total_alloc_code)) {
            g_jit_arena_disabled = 1;
            llvmir_jit_flush_all_impl(0);
        } else {
            g_jit_data_used = saved_data_used;
        }
        g_jit_stat_declined++; return NULL;
    }

    /* Compact u32_pool tail immediately so unused slack is reclaimed in RW data slab */
    {
        uint32_t u32_end_off = (uint32_t)((uint8_t *)(u32_pool + u32_len) - g_jit_data_base);
        g_jit_data_used = (u32_end_off + 7U) & ~7U;
    }

    /* Re-seal code page(s) RX immediately & flush I-cache on AArch64 (strict W^X!) */
    if (!llvmir_jit_end_code_write((void *)p_start, p_len, alloc_base, total_alloc_code)) {
        g_jit_arena_disabled = 1;
        llvmir_jit_flush_all_impl(0);
        g_jit_stat_declined++;
        return NULL;
    }
    g_jit_code_used += code_aligned;

    /* Populate PC map (OSR + ReturnMap send resume points) */
    uint16_t pc_i = 0;
    for (uint32_t i = 0; i < n_insns; i++) {
        const LLVMIRJitInsn *ins = &insns[i];
        if (ins->pc == 0 || is_back_target[ins->pc]) {
            pcs[pc_i].bc_off   = (uint16_t)(bc_start + ins->pc);
            pcs[pc_i].code_off = (uint16_t)ins->code_off;
            pcs[pc_i].in_tos   = ins->in_tos;
            pcs[pc_i].is_send  = 0;
            pc_i++;
        }
        if (ins->is_send) {
            uint16_t cip_off = (uint16_t)(bc_start + ins->pc + ins->byte_len - 1U);
            /* Resume at ins->code_end (which runs optional post_flush if next_pc expects TOS=0!) */
            pcs[pc_i].bc_off   = cip_off;
            pcs[pc_i].code_off = (uint16_t)ins->code_end;
            pcs[pc_i].in_tos   = 1U;
            pcs[pc_i].is_send  = 1U;
            pc_i++;
            llvmir_retmap_put((char *)(uintptr_t)m + cip_off, code_dst + ins->code_end);
        }
        if (ins->resume_stencil_id != 0xFFFFU) {
            uint16_t cip_off = (uint16_t)(bc_start + ins->cmp_pc);
            pcs[pc_i].bc_off   = cip_off;
            pcs[pc_i].code_off = (uint16_t)ins->resume_off;
            pcs[pc_i].in_tos   = 1U;
            pcs[pc_i].is_send  = 1U;
            pc_i++;
            llvmir_retmap_put((char *)(uintptr_t)m + cip_off, code_dst + ins->resume_off);
        }
    }

    /* Record JitMethod in metadata table + hash map + direct-mapped block cache */
    uint32_t midx = g_jit_num_methods++;
    LLVMIRJitMethod *jm = &g_jit_methods[midx];
    jm->method      = m;
    jm->code        = code_dst;
    jm->jit_entry   = jit_entry;
    jm->code_size   = total_alloc_code;
    jm->num_pcs     = pc_i;
    jm->num_pics    = num_pics;
    jm->valid       = 1U;
    jm->in_newspace = (uint8_t)llvmir_oop_in_newspace(m);
    jm->has_aot_key = 0U;
    jm->hints       = (uint8_t)jhints;
    jm->hot_score   = (uint32_t)LLVMIR_JIT_THRESHOLD;
    jm->osr_count   = 0U;
    jm->pcs         = pcs;
    jm->pics        = pics;
    jm->pic_meta    = pic_meta;
#ifdef LLVM_IR_AOT
    jm->snapshotted_score = 0U;
    jm->snapshotted_osr   = 0U;
    jm->key_header_oop    = 0ULL;
    jm->key_hash          = 0ULL;
    jm->key_lit_hash      = 0ULL;
    jm->key_bc_len        = 0U;
    jm->pad1              = 0U;
    jm->pic_epoch         = g_aot_epoch;
    jm->entry_epoch       = 0ULL;
    jm->entry_rcvr_ci     = 0U;
    jm->entry_arg_ci[0]   = 0U;
    jm->entry_arg_ci[1]   = 0U;
    jm->entry_arg_ci[2]   = 0U;
    jm->entry_arg_ci[3]   = 0U;
    jm->entry_mono_mask   = 0U;
    jm->entry_nargs       = 0U;
    jm->entry_pad         = 0U;
    if (!is_block) {
        LLVMIRAotMethodKey aot_key;
        if (llvmir_aot_compute_key_impl((uintptr_t)m, &aot_key)) {
            jm->has_aot_key    = 1U;
            jm->key_header_oop = aot_key.header_oop;
            jm->key_hash       = aot_key.hash;
            jm->key_lit_hash   = aot_key.lit_hash;
            jm->key_bc_len     = aot_key.bc_len;
            llvmir_p2_telemetry_snapshot_method(jm);
        }
    }
#endif
    if (jm->in_newspace) g_jit_has_newspace_refs = 1U;

    llvmir_jit_mark_seen(m);
    llvmir_jit_mhash_insert(m, (int32_t)midx);
    uint32_t mt_ix = (uint32_t)(((uint64_t)m >> 4) & LLVMIR_JIT_MTBL_MASK);
    g_jit_mtbl[mt_ix].method = m;
    /* Bit 0 tags CompiledBlocks; bit 1 tags blocks with num_temps <= num_args (zero extra nil temps)! */
    uintptr_t blk_tags = is_block ? (1ULL | ((num_temps <= num_args) ? 2ULL : 0ULL)) : 0ULL;
    g_jit_mtbl[mt_ix].code   = (void *)((uintptr_t)code_dst | blk_tags);

    /* Upgrade pending PIC slots targeting `m` in O(pending) (no 256 KB methodCache scan!) */
    if (!g_jit_pending_pic_overflow) {
        uint32_t write_i = 0;
        for (uint32_t i = 0; i < g_jit_pending_pic_cnt; i++) {
            LLVMIRPicSlot *ps = g_jit_pending_pics[i];
            if (ps->target_entry != (void *)&llvmir_jit_callee_tierup_stub) {
                continue; /* Already upgraded or cleared */
            }
            if (ps->callee_method == m) {
                ps->target_entry = jit_entry;
#ifdef LLVM_IR_AOT
                if (!is_block) llvmir_jit_meet_pending_pic_slot(jm, num_args, ps);
#endif
                continue;
            }
            g_jit_pending_pics[write_i++] = ps;
        }
        g_jit_pending_pic_cnt = write_i;
    } else {
        for (uint32_t i = 0; i < midx; i++) {
            LLVMIRJitMethod *other = &g_jit_methods[i];
            if (!other->valid) continue;
            for (uint16_t p = 0; p < other->num_pics; p++) {
                for (uint32_t w = 0; w < LLVMIR_PIC_WAYS; w++) {
                    if (other->pics[p].ways[w].callee_method == m
                        && other->pics[p].ways[w].target_entry == (void *)&llvmir_jit_callee_tierup_stub) {
                        other->pics[p].ways[w].target_entry = jit_entry;
#ifdef LLVM_IR_AOT
                        if (!is_block) llvmir_jit_meet_pending_pic_slot(jm, num_args, &other->pics[p].ways[w]);
#endif
                    }
                }
            }
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    uint64_t dt_ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ULL
                   + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
    g_jit_stat_compiles++;
    if ((jhints & LLVMIR_JIT_HINT_EAGER) != 0U) {
        g_jit_stat_hint_eager++;
    }
    g_jit_stat_compile_ns += dt_ns;
    if (dt_ns > g_jit_stat_compile_ns_max) g_jit_stat_compile_ns_max = dt_ns;
    g_jit_stat_hot_bytes  += hot_alloc_bytes;
    g_jit_stat_cold_bytes += total_cold;
    g_jit_stat_code_bytes += total_alloc_code;
    if (g_jit_lat_count < LLVMIR_JIT_LAT_SAMPLES) {
        g_jit_lat_samples[g_jit_lat_count++] = (dt_ns > UINT32_MAX) ? UINT32_MAX : (uint32_t)dt_ns;
    }
    if (__builtin_expect(g_jit_perf_map_enabled, 0)) {
        llvmir_jit_perf_map_write_method(m, is_block, alloc_base, total_alloc_code);
    }

    return jm;
}

/* =========================================================================
 * Runtime C Helpers called by Permanent Static ghccc Thunks in interp_pass1.o
 * ========================================================================= */
int32_t
llvmir_rt_jit_compile(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp,
                      Oop arg_method, sqIntptr_t *arg_mc_entry)
{
    (void)arg_ip; (void)arg_sp; (void)arg_fp;
    uint64_t fg = g_jit_stat_flushes;
    LLVMIRJitMethod *jm = llvmir_jit_compile_method(arg_method);
    if (g_jit_stat_flushes != fg) llvmir_sync_hot_state(st);
    if (jm) {
#ifdef LLVM_IR_AOT
        llvmir_jit_record_frame_types(jm, arg_method, arg_fp);
        llvmir_p2_telemetry_snapshot_method(jm);
#endif
        if (arg_mc_entry && arg_mc_entry[MethodCacheMethod] == (sqInt)arg_method) {
            /* An AOT entry that has counted down to here keeps its flag and slot in w[13], for the AOT
             * callers; a flush replaces this address (llvmir_jit_restore_aot_mc_entry). */
            arg_mc_entry[7] = (sqIntptr_t)jm->code;
        }
        st->jitOutEntry = jm->code;
        return 1;
    }
    if (arg_mc_entry) {
#ifdef LLVM_IR_AOT
        if (((int32_t *)arg_mc_entry)[13] < -1 && arg_mc_entry[7] != 0) {
            /* Pass 2 declined an AOT method: keep AOT active with cnt=0 (zero further retries!) */
            st->jitOutEntry = (void *)arg_mc_entry[7];
            return 1;
        }
#endif
        /* Decline further retries on this cache entry until refilled */
        ((int32_t *)arg_mc_entry)[13] = -1;
    }
    st->jitOutEntry = NULL;
    return 0;
}

int32_t
llvmir_rt_jit_compile_block(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp,
                            Oop arg_method)
{
    (void)arg_ip; (void)arg_sp; (void)arg_fp;
    uint32_t cix = (uint32_t)(((uint64_t)arg_method >> 4) & LLVMIR_BLK_CNT_MASK);
    g_jit_blk_cnts[cix] = 0U;
    if (g_jit_declined_blk[cix & 255U] == arg_method) {
        st->jitOutEntry = NULL;
        return 0;
    }
    uint64_t fg = g_jit_stat_flushes;
    LLVMIRJitMethod *jm = llvmir_jit_compile_method(arg_method);
    if (g_jit_stat_flushes != fg) llvmir_sync_hot_state(st);
    g_jit_blk_cnts[cix] = 0U;
    if (jm) {
#ifdef LLVM_IR_AOT
        llvmir_jit_record_frame_types(jm, arg_method, arg_fp);
        llvmir_p2_telemetry_snapshot_method(jm);
#endif
        st->jitOutEntry = jm->code;
        return 1;
    }
#ifdef LLVM_IR_AOT
    if (OOP_IS_PTR(arg_method)) {
        int32_t aidx = llvmir_aot_lookup_index(arg_method);
        if (aidx >= 0) {
            LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
            if (as->e.jit_e0 != NULL) {
                as->hits++;
                uint32_t mt_ix = (uint32_t)(((uint64_t)arg_method >> 4) & LLVMIR_JIT_MTBL_MASK);
                g_jit_mtbl[mt_ix].method = arg_method;
                g_jit_mtbl[mt_ix].code   = as->e.jit_e0;
                if (llvmir_oop_in_newspace(arg_method)) g_jit_has_newspace_refs = 1U;
                llvmir_jit_mark_seen(arg_method);
                st->jitOutEntry = as->e.jit_e0;
                return 1;
            }
        }
    }
#endif
    if (OOP_IS_PTR(arg_method)) {
        g_jit_declined_blk[cix & 255U] = arg_method;
        if (llvmir_oop_in_newspace(arg_method)) g_jit_has_newspace_refs = 1U;
    }
    st->jitOutEntry = NULL;
    return 0;
}

void *
llvmir_rt_jit_return_miss(LLVMIRHotState *st, char *arg_next_ip, Oop arg_caller_method)
{
    (void)st;
    if (__builtin_expect(g_jit_prof_enabled, 0)) g_jit_prof_return_miss++;
    LLVMIRJitMethod *jm = llvmir_jit_find_method(arg_caller_method);
    char *cip = arg_next_ip - 1;
    if (!jm) {
        if (__builtin_expect(g_jit_prof_enabled, 0)) g_jit_prof_rm_no_jm++;
        /* Negative-cache OldSpace non-JIT callers in ReturnMap so subsequent returns
         * jump straight to Pass 1 without a C call! Overwritten when method JIT-compiles. */
        if (!llvmir_oop_in_newspace(arg_caller_method)) {
            llvmir_retmap_put(cip, (void *)&llvmir_jit_resume_p1_s1);
        }
        return NULL;
    }
    intptr_t diff = (intptr_t)cip - (intptr_t)arg_caller_method;
    if (diff < 0 || diff > 65535) {
        if (__builtin_expect(g_jit_prof_enabled, 0)) g_jit_prof_rm_no_pc++;
        return NULL;
    }
    uint16_t want = (uint16_t)diff;
    uint32_t lo = 0, hi = jm->num_pcs;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        if (jm->pcs[mid].bc_off < want) lo = mid + 1U;
        else hi = mid;
    }
    for (uint32_t k = lo; k < jm->num_pcs && jm->pcs[k].bc_off == want; k++) {
        if (jm->pcs[k].is_send) {
            void *rpc = jm->code + jm->pcs[k].code_off;
            llvmir_retmap_put(cip, rpc);
            if (__builtin_expect(g_jit_prof_enabled, 0)) g_jit_prof_rm_healed++;
            return rpc;
        }
    }
    if (__builtin_expect(g_jit_prof_enabled, 0)) g_jit_prof_rm_no_pc++;
    /* Compiled, but this bytecode has no resume point: do not search for it every time.
     * Compiling the method again overwrites the entries it does have. */
    if (!llvmir_oop_in_newspace(arg_caller_method)) {
        llvmir_retmap_put(cip, (void *)&llvmir_jit_resume_p1_s1);
    }
    return NULL;
}

static void
llvmir_jit_try_eager_on_send_miss(LLVMIRHotState *st, char *arg_fp)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (st->out_fp == arg_fp) return;
    Oop m = st->out_method;
    sqInt p = GIV(lastMethodCacheProbeWrite);
    int has_mc = (p >= 0 && p < MethodCacheSize
                  && GIV(methodCache)[p + MethodCacheMethod] == (sqInt)m);
    if (has_mc) {
        if (GIV(methodCache)[p + MethodCachePrimFunction] != 0) return;
        if (((int32_t *)&GIV(methodCache)[p])[13] == -1) return;
    }
    uint32_t jh = llvmir_jit_method_hints(m); /* last: it reads the pragmas of the method */
    if ((jh & LLVMIR_JIT_HINT_EAGER) == 0U || (jh & LLVMIR_JIT_HINT_NEVER) != 0U) return;
    uint64_t fg = g_jit_stat_flushes;
    LLVMIRJitMethod *jm = llvmir_jit_compile_method(m);
    if (g_jit_stat_flushes != fg) llvmir_sync_hot_state(st);
#ifdef LLVM_IR_AOT
    if (jm) {
        llvmir_jit_record_frame_types(jm, m, st->out_fp);
        llvmir_p2_telemetry_snapshot_method(jm);
    }
#endif
    if (has_mc && GIV(methodCache)[p + MethodCacheMethod] == (sqInt)m) {
        if (jm) {
            GIV(methodCache)[p + 7] = (sqIntptr_t)jm->code;
            ((uint32_t *)&GIV(methodCache)[p])[13] = 0U;
        } else if (GIV(methodCache)[p + 7] == 0) {
            /* Declined: mark cache entry so subsequent misses/hits do not retry compilation */
            ((int32_t *)&GIV(methodCache)[p])[13] = -1;
        }
    }
}

/* Try OSR into JIT after heartbeat/stack-overflow check (State 0 only!) */
static void
llvmir_jit_try_osr(LLVMIRHotState *st, int allow_compile)
{
    st->jitOutEntry = NULL;
    Oop m = st->out_method;
    int is_method_entry = 0;
    if (OOP_IS_PTR(m)) {
        uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8);
        char *entry_ip = (char *)(uintptr_t)m + ((hd & 262136ULL) + 16ULL);
        is_method_entry = (st->out_ip == entry_ip);
    }
    /* Ultra-fast O(1) g_jit_mtbl lookup for method-entry OSR (covers ~99% of stack-overflow OSRs!) */
    if (is_method_entry) {
        uint32_t mt_ix = (uint32_t)(((uint64_t)m >> 4) & LLVMIR_JIT_MTBL_MASK);
        if (g_jit_mtbl[mt_ix].method == m) {
            uintptr_t raw = (uintptr_t)g_jit_mtbl[mt_ix].code & ~(uintptr_t)3U;
            if (llvmir_jit_in_code_arena((void *)raw)) {
                st->jitOutEntry = (void *)raw;
                g_jit_stat_osr_entries++;
                LLVMIRJitMethod *jm_fast = llvmir_jit_find_method(m);
                if (jm_fast) {
                    jm_fast->osr_count++;
                    jm_fast->hot_score += 32U;
#ifdef LLVM_IR_AOT
                    llvmir_jit_record_frame_types(jm_fast, m, st->out_fp);
                    /* A callee entered from an interpreted send takes this path on every call: copy its
                     * score only every 32 entries (readers and flushes take a snapshot of their own). */
                    if ((uint32_t)(jm_fast->hot_score - jm_fast->snapshotted_score) >= 1024U) {
                        llvmir_p2_telemetry_snapshot_method(jm_fast);
                    }
#endif
                }
                return;
            }
        }
    }
    /* Reading the hints walks the pragmas of the method, so look for compiled code first. Compiled
     * code never belongs to a <llvmJit: #never> method and remembers its own hints; it is dropped
     * whenever the method is written to, moved, or becomes another object. */
    LLVMIRJitMethod *jm = llvmir_jit_find_method(m);
    if (!jm && !allow_compile && !is_method_entry) return;
    uint32_t jhints = jm ? jm->hints : llvmir_jit_method_hints(m);
    if ((jhints & LLVMIR_JIT_HINT_NEVER) != 0U) return;
    if ((jhints & LLVMIR_JIT_HINT_NO_OSR) != 0U && !is_method_entry) {
        /* Disable mid-method / back-edge heartbeat OSR while keeping normal PC-0 entry-point JIT tier-up intact. */
        g_jit_stat_hint_no_osr++;
        return;
    }
    if (!jm && (allow_compile || (jhints & LLVMIR_JIT_HINT_EAGER) != 0U)) {
        uint64_t fg = g_jit_stat_flushes;
        jm = llvmir_jit_compile_method(m);
        if (g_jit_stat_flushes != fg) llvmir_sync_hot_state(st);
    }
    if (!jm || jm->num_pcs == 0U) return;
    intptr_t diff = (intptr_t)st->out_ip - (intptr_t)m;
    if (diff < 0 || diff > 65535) return;
    uint16_t want = (uint16_t)diff;
    /* O(1) method-entry fast path (covers almost all stack-overflow OSRs!) */
    if (jm->pcs[0].bc_off == want && !jm->pcs[0].is_send && jm->pcs[0].in_tos == 0U) {
        st->jitOutEntry = jm->code + jm->pcs[0].code_off;
        g_jit_stat_osr_entries++;
        jm->osr_count++;
        jm->hot_score += 32U;
#ifdef LLVM_IR_AOT
        llvmir_jit_record_frame_types(jm, m, st->out_fp);
        llvmir_p2_telemetry_snapshot_method(jm);
#endif
        return;
    }
    uint32_t lo = 1U, hi = jm->num_pcs;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        if (jm->pcs[mid].bc_off < want) lo = mid + 1U;
        else hi = mid;
    }
    for (uint32_t k = lo; k < jm->num_pcs && jm->pcs[k].bc_off == want; k++) {
        if (!jm->pcs[k].is_send && jm->pcs[k].in_tos == 0U) {
            st->jitOutEntry = jm->code + jm->pcs[k].code_off;
            g_jit_stat_osr_entries++;
            jm->osr_count++;
            jm->hot_score += 32U;
#ifdef LLVM_IR_AOT
            llvmir_jit_record_frame_types(jm, m, st->out_fp);
            llvmir_p2_telemetry_snapshot_method(jm);
#endif
            return;
        }
    }
}

/* After interpretGeneric ran a whole arithmetic or comparison bytecode without leaving the frame:
 * its result is on the stack, so resume in the JIT after it, if there is code for that point. */
static inline int
llvmir_jit_try_resume_after_arith(LLVMIRHotState *st, char *arg_ip, char *arg_sp, char *arg_fp, Oop arg_method)
{
    if (st->out_fp != arg_fp || st->out_method != arg_method
        || st->out_ip != arg_ip + 1 || st->out_sp != arg_sp + 8) return 0;
    llvmir_jit_try_retmap_after_prim(st, arg_ip);
    return st->jitOutEntry != NULL;
}

/* A bytecode run by llvmir_rt_generic activated a method or block that is not compiled yet. Such
 * activations bypass the methodCache and PIC tier-up counters, so count them here. */
static void
llvmir_jit_tick_generic_activation(LLVMIRHotState *st)
{
    Oop m = st->out_method;
    if (!OOP_IS_PTR(m)) return;
    uint64_t hd = *(uint64_t *)((char *)(uintptr_t)m + 8);
    if (st->out_ip != (char *)(uintptr_t)m + ((hd & 0x3FFF8ULL) + 16ULL)) return; /* e.g. a return */
    uint32_t cix = (uint32_t)(((uint64_t)m >> 4) & LLVMIR_BLK_CNT_MASK);
    if (++g_jit_blk_cnts[cix] < (uint32_t)LLVMIR_JIT_THRESHOLD) return;
    g_jit_blk_cnts[cix] = 0U;
    if (g_jit_declined_blk[cix & 255U] == m) return;
    llvmir_jit_try_osr(st, 1);
#ifdef LLVM_IR_AOT
    if (llvmir_aot_lookup_index(m) >= 0) return; /* never mark a Pass 3 method as declined */
#endif
    if (!st->jitOutEntry && llvmir_jit_find_method(m) == NULL) {
        g_jit_declined_blk[cix & 255U] = m;
        if (llvmir_oop_in_newspace(m)) g_jit_has_newspace_refs = 1U;
    }
}

/* Check if a leaf C primitive can resume straight into a JIT caller via ReturnMap
 * (self-heals ReturnMap on hash collision). */
static void
llvmir_jit_try_retmap_after_prim(LLVMIRHotState *st, char *caller_ip)
{
    st->jitOutEntry = NULL;
    uint32_t rix = llvmir_retmap_idx(caller_ip);
    void *rpc = NULL;
    if (g_jit_ret_map[rix].caller_ip == caller_ip) {
        rpc = g_jit_ret_map[rix].resume_pc;
    } else {
        rpc = llvmir_rt_jit_return_miss(st, caller_ip + 1, st->out_method);
    }
    if (rpc && rpc != (void *)&llvmir_jit_resume_p1_s1) {
        st->out_tos     = *(Oop *)st->out_sp;
        st->out_sp     += 8;
        st->jitOutEntry = rpc;
    }
}

static inline LLVMIRPicSlot *
llvmir_jit_pick_pic_slot(LLVMIRPic *pic, uint32_t rtag, uint8_t *out_evicted)
{
    if (out_evicted) *out_evicted = 0U;
    for (uint32_t w = 0; w < LLVMIR_PIC_WAYS; w++) {
        if (pic->ways[w].class_tag == rtag) return &pic->ways[w];
    }
    for (uint32_t w = 0; w < LLVMIR_PIC_WAYS; w++) {
        if (pic->ways[w].class_tag == 0U) return &pic->ways[w];
    }
    /* All 4 ways occupied with distinct non-zero class_tags: round-robin evict among Ways 0..3 */
    if (out_evicted) *out_evicted = 1U;
    return &pic->ways[g_jit_pic_evict_rr++ & (LLVMIR_PIC_WAYS - 1U)];
}

static inline int
llvmir_sym_equals(Oop sym, const char *lit_str, size_t lit_len)
{
    if (!OOP_IS_PTR(sym)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)sym;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    if (fmt < 16U || fmt > 23U) return 0;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)sym + 7);
    if (ns == 255ULL) ns = (*(uint64_t *)((char *)(uintptr_t)sym - 8)) & 0x00FFFFFFFFFFFFFFULL;
    uint64_t blen = ns * 8ULL - (uint64_t)(fmt & 7U);
    if (blen != (uint64_t)lit_len) return 0;
    return memcmp((const char *)(uintptr_t)sym + 8, lit_str, lit_len) == 0;
}

/* Select a direct hardware-RSB leaf stub (or wrapped generic C-prim trampoline)
 * for a verified methodCache C-primitive hit. Strictly gated on exact `nargs`! */
static void *
llvmir_jit_select_prim_stub(Oop callee_m, sqIntptr_t pf, uint32_t rtag, uint32_t nargs, uint32_t mc_nargs)
{
    if (mc_nargs != nargs) return NULL;
    if (pf <= MaxQuickPrimitiveIndex) return NULL;
    if (pf == (sqIntptr_t)llvmir_prim_multi_dispatch
        || pf == (sqIntptr_t)llvmir_prim_call_next_method) {
        return NULL;
    }
    uint32_t prim_idx = llvmir_extract_prim_index(callee_m, pf);

    /* Direct hardware-RSB FullBlockClosure / CleanBlockClosure activation (value, value:, value:value:, valueNoContextSwitch) */
    if (pf == (sqIntptr_t)primitiveFullClosureValue
        && (rtag == SPUR_CLASS_FULL_CLOSURE_IDX || (g_clean_closure_ci != 0U && rtag == g_clean_closure_ci))) {
        if (nargs == 0U) return (void *)&llvmir_jit_pic_block_0;
        if (nargs == 1U) return (void *)&llvmir_jit_pic_block_1;
        if (nargs == 2U) return (void *)&llvmir_jit_pic_block_2;
    }
    if (pf == (sqIntptr_t)primitiveFullClosureValueNoContextSwitch
        && (rtag == SPUR_CLASS_FULL_CLOSURE_IDX || (g_clean_closure_ci != 0U && rtag == g_clean_closure_ci))
        && nargs == 0U) {
        return (void *)&llvmir_jit_pic_block_0_nocs;
    }

    if (nargs == 0U) {
        if (pf == (sqIntptr_t)primitiveClass)               return (void *)&llvmir_jit_prim_class;
        if (pf == (sqIntptr_t)primitiveNew)                 return (void *)&llvmir_jit_prim_basic_new;
        if (pf == (sqIntptr_t)primitiveAsFloat)             return (void *)&llvmir_jit_prim_as_float;
        if (prim_idx == 551U)                               return (void *)&llvmir_jit_prim_truncated;
        if (pf == (sqIntptr_t)primitiveHashMultiply)        return (void *)&llvmir_jit_prim_hash_multiply;
        if (pf == (sqIntptr_t)primitiveImmediateAsInteger)  return (void *)&llvmir_jit_prim_imm_as_int;
        if (pf == (sqIntptr_t)primitiveIdentityHash
            || pf == (sqIntptr_t)primitiveBehaviorHash)     return (void *)&llvmir_jit_prim_id_hash;
        if (pf == (sqIntptr_t)primitiveSize)                return (void *)&llvmir_jit_prim_size;
        if (pf == (sqIntptr_t)primitiveClone)               return (void *)&llvmir_jit_prim_clone;
        if (pf == (sqIntptr_t)primitiveAsCharacter)         return (void *)&llvmir_jit_prim_smi_as_char;
    } else if (nargs == 1U) {
        if (pf == (sqIntptr_t)primitiveMakePoint)           return (void *)&llvmir_jit_prim_make_point;
        if (pf == (sqIntptr_t)primitiveIntegerAt)           return (void *)&llvmir_jit_prim_int_at;
        if (prim_idx == 83U)                                return (void *)&llvmir_jit_prim_perform_0;
        if (pf == (sqIntptr_t)primitiveBitXor)              return (void *)&llvmir_jit_prim_bitxor;
        if (pf == (sqIntptr_t)primitiveBitAnd)              return (void *)&llvmir_jit_prim_bitand;
        if (pf == (sqIntptr_t)primitiveBitOr)               return (void *)&llvmir_jit_prim_bitor;
        if (pf == (sqIntptr_t)primitiveBitShift)            return (void *)&llvmir_jit_prim_bitshift;
        if (pf == (sqIntptr_t)primitiveAdd)                 return (void *)&llvmir_jit_prim_add;
        if (pf == (sqIntptr_t)primitiveSubtract)            return (void *)&llvmir_jit_prim_sub;
        if (pf == (sqIntptr_t)primitiveMultiply)            return (void *)&llvmir_jit_prim_mul;
        if (pf == (sqIntptr_t)primitiveMod)                 return (void *)&llvmir_jit_prim_mod;
        if (pf == (sqIntptr_t)primitiveDiv)                 return (void *)&llvmir_jit_prim_intdiv;
        if (pf == (sqIntptr_t)primitiveLessThan)            return (void *)&llvmir_jit_prim_lt;
        if (pf == (sqIntptr_t)primitiveGreaterThan)         return (void *)&llvmir_jit_prim_gt;
        if (pf == (sqIntptr_t)primitiveLessOrEqual)         return (void *)&llvmir_jit_prim_le;
        if (pf == (sqIntptr_t)primitiveGreaterOrEqual)      return (void *)&llvmir_jit_prim_ge;
        if (pf == (sqIntptr_t)primitiveEqual)               return (void *)&llvmir_jit_prim_eq;
        if (pf == (sqIntptr_t)primitiveNotEqual)            return (void *)&llvmir_jit_prim_ne;
        if (pf == (sqIntptr_t)primitiveNewWithArg)          return (void *)&llvmir_jit_prim_basic_new_arg;
        if (pf == (sqIntptr_t)primitiveAsCharacter)         return (void *)&llvmir_jit_prim_as_char;
        if (pf == (sqIntptr_t)primitiveIdentical)           return (void *)&llvmir_jit_prim_identical;
        if (pf == (sqIntptr_t)primitiveNotIdentical)        return (void *)&llvmir_jit_prim_not_identical;
        if (pf == (sqIntptr_t)primitiveAt)                  return (void *)&llvmir_jit_prim_at;
        if (pf == (sqIntptr_t)primitiveStringAt)            return (void *)&llvmir_jit_prim_string_at;
        if (pf == (sqIntptr_t)primitiveObjectAt)            return (void *)&llvmir_jit_prim_object_at;
        if (pf == (sqIntptr_t)primitiveStringCompareWith)   return (void *)&llvmir_jit_prim_string_compare;
    } else if (nargs == 2U) {
        if (pf == (sqIntptr_t)primitiveAtPut)               return (void *)&llvmir_jit_prim_at_put;
        if (pf == (sqIntptr_t)primitiveStringAtPut)         return (void *)&llvmir_jit_prim_string_at_put;
        if (pf == (sqIntptr_t)primitiveIntegerAtPut)        return (void *)&llvmir_jit_prim_int_at_put;
        if (prim_idx == 83U)                                return (void *)&llvmir_jit_prim_perform_1;
        if (prim_idx == 84U && pf == (sqIntptr_t)primitivePerformWithArgs)
            return (void *)&llvmir_jit_prim_perform_with_args;
    } else if (nargs == 4U) {
        if (pf == (sqIntptr_t)primitiveStringReplace)       return (void *)&llvmir_jit_prim_string_replace;
    }

    /* Named MiscPrimitivePlugin direct RSB leaf stubs (verified via literal 0!) */
    if (prim_idx == 117U && pf != (sqIntptr_t)primitiveExternalCall && OOP_IS_PTR(callee_m)) {
        uint64_t hd = *(uint64_t *)((char *)(uintptr_t)callee_m + 8);
        uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
        if (nlits > 0U) {
            Oop lit0 = *(Oop *)((char *)(uintptr_t)callee_m + 16);
            if (OOP_IS_PTR(lit0) && (((*(uint32_t *)(uintptr_t)lit0) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) == 2U
                && *(uint8_t *)((char *)(uintptr_t)lit0 + 7) == 4U) {
                Oop mod_sym = *(Oop *)((char *)(uintptr_t)lit0 + 8);
                Oop fn_sym  = *(Oop *)((char *)(uintptr_t)lit0 + 16);
                if (llvmir_sym_equals(mod_sym, "MiscPrimitivePlugin", 19)) {
                    if (nargs == 2U && llvmir_sym_equals(fn_sym, "primitiveStringHash", 19)) {
                        return (void *)&llvmir_jit_prim_string_hash;
                    }
                    if (nargs == 3U && llvmir_sym_equals(fn_sym, "primitiveIndexOfAsciiInString", 29)) {
                        return (void *)&llvmir_jit_prim_index_of_ascii;
                    }
                }
            }
        }
    }

    /* Generic wrapped C-prim PIC trampoline for other safe leaf C primitives (0..4 args):
     * skips pic_miss + methodCache hash on every call! Exclude perform/meta/unresolved-extcall. */
    if (nargs <= 4U && prim_idx > 0U
        && prim_idx != 83U && prim_idx != 84U && prim_idx != 100U
        && prim_idx != 118U && prim_idx != 188U && prim_idx != 189U
        && prim_idx != 218U && prim_idx != 240U
        && !(prim_idx == 117U && pf == (sqIntptr_t)primitiveExternalCall)) {
        static void * const fb_tbl[5] = {
            (void *)&llvmir_jit_prim_fallback_0,
            (void *)&llvmir_jit_prim_fallback_1,
            (void *)&llvmir_jit_prim_fallback_2,
            (void *)&llvmir_jit_prim_fallback_3,
            (void *)&llvmir_jit_prim_fallback_4,
        };
        return fb_tbl[nargs];
    }
    return NULL;
}

/* The special selectors #at: and #at:put: have no PIC. When a class whose method is
 * primitiveIntegerAt[Put] on 32-bit elements enters the megamorphic cache, publish it in the hot
 * state: send_at[_put]_cold_s1 then handles it inline. Invalidated with the other fast classes. */
static void
llvmir_jit_learn_int32_class(LLVMIRHotState *st, Oop sel, uint32_t rtag, void *target, Oop callee_m, uint32_t set_ix)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    int is_put = (target == (void *)&llvmir_jit_prim_int_at_put);
    if (!is_put && target != (void *)&llvmir_jit_prim_int_at) return;
    if (llvmir_oop_in_newspace(callee_m)) return;
    Oop spls = st->specialSelectorsOop;
    if (spls == 0 || !OOP_IS_PTR(spls)) return;
    if (sel != *(Oop *)((char *)(uintptr_t)spls + 8U + (is_put ? 17U : 16U) * 16U)) return;
    g_jit_i32_mega_set[is_put] = set_ix;
    if (is_put) {
        g_jit_fc_i32_ap = LLVMIR_INT32_CLASS_MATCH(rtag);
        st->int32AtPutMatch = g_jit_fc_i32_ap;
    } else {
        g_jit_fc_i32_at = LLVMIR_INT32_CLASS_MATCH(rtag);
        st->int32AtMatch = g_jit_fc_i32_at;
    }
    g_hot_state_gen++;
}

/* RSB-preserving L1 megamorphic cache fill helper called from llvmir_jit_mega_send_{0,1,2}.
 * Probes methodCache WITHOUT triggering GC, compilation, or arena flush.
 * On hit: installs into g_jit_mega_cache, stores callee_m in st->jitScratch1, returns target_entry.
 * On miss: leaves st->jitScratch1 (caller's pic pointer!) UNTOUCHED and returns NULL so
 * llvmir_jit_mega_miss_{na} -> pic_miss handles cold lookup/compilation safely. */
void *
llvmir_rt_jit_mega_fill(LLVMIRHotState *st, Oop sel, uint64_t ctag64, uint32_t nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t rtag = (uint32_t)ctag64;
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_mega_fill_total++;
        if (nargs < 4U) g_jit_prof_mega_fill_by_na[nargs]++;
    }
    if (rtag == 0U || rtag == SPUR_FWD_PUN) return NULL;
    /* Reject forwarded selectors (e.g. ByteSymbol>>pinInMemory / moveToPermSpace):
     * never install a forwarder Oop into g_jit_mega_cache; let pic_miss follow it. */
    if (__builtin_expect(OOP_IS_PTR(sel)
                         && (((*(uint32_t *)(uintptr_t)sel) & SPUR_FWD_MASK) == 0U), 0)) {
        return NULL;
    }

    uint32_t h = LLVMIR_MCHASH((uint32_t)sel, rtag);
    sqIntptr_t *mc_hit = NULL;
    for (int p = 0; p < 3; p++) {
        uint32_t off = (h >> p) & MethodCacheMask;
        sqIntptr_t *e = &GIV(methodCache)[off];
        if ((Oop)e[MethodCacheSelector] == sel && (uint32_t)e[MethodCacheClass] == rtag) {
            mc_hit = e;
            break;
        }
    }
    if (!mc_hit) return NULL;

    uint32_t *w = (uint32_t *)mc_hit;
    uint32_t mc_na = (w[12] >> 8) & 255U;
    if (mc_na != nargs) return NULL;

    sqIntptr_t pf = mc_hit[MethodCachePrimFunction];
    Oop callee_m  = (Oop)mc_hit[MethodCacheMethod];
    void *target  = NULL;

    if (pf == 0) {
        uint32_t ip_off = w[10];
        uint32_t nn     = w[11];
        if (nn >= 254U || ip_off > 65535U) return NULL;
        LLVMIRJitMethod *jm = llvmir_jit_find_method(callee_m);
        if (!jm || !jm->jit_entry) return NULL;
        target = jm->jit_entry;
    } else if (pf >= 256 && pf < 296 && nargs == 0U) {
        if (rtag == SPUR_CLASS_CONTEXT_IDX && pf >= 264 && pf <= 266) return NULL;
        target = llvmir_jit_quick_stubs[pf - 256];
    } else if (pf > MaxQuickPrimitiveIndex) {
        target = llvmir_jit_select_prim_stub(callee_m, pf, rtag, nargs, mc_na);
        if (!target) return NULL;
    } else {
        return NULL;
    }

    uint64_t sh = ((uint64_t)sel >> 3) ^ ((uint64_t)sel >> 14);
    uint64_t ch = (uint64_t)rtag ^ ((uint64_t)rtag << 5) ^ ((uint64_t)rtag >> 6);
    uint32_t set_ix = (uint32_t)((sh ^ ch) & LLVMIR_JIT_MEGA_SET_MASK);
    LLVMIRMegaEntry *w0 = &g_jit_mega_cache[set_ix * 2U];
    LLVMIRMegaEntry *w1 = w0 + 1;
    LLVMIRMegaEntry *me;
    if (w0->selector == 0
        || (w0->selector == sel && w0->class_tag == rtag && w0->nargs == nargs)) {
        me = w0;
    } else if (w1->selector == sel && w1->class_tag == rtag && w1->nargs == nargs) {
        me = w1;
    } else {
        *w1 = *w0;
        me = w0;
    }
    me->selector      = sel;
    me->class_tag     = rtag;
    me->nargs         = nargs;
    me->callee_method = callee_m;
    me->target_entry  = target;
    if (llvmir_oop_in_newspace(callee_m) || llvmir_oop_in_newspace(sel)) {
        g_jit_has_newspace_refs = 1U;
    }
    llvmir_jit_mark_seen(callee_m);
    llvmir_jit_learn_int32_class(st, sel, rtag, target, callee_m, set_ix);
    st->jitScratch1 = (void *)(uintptr_t)callee_m;
    return target;
}

/* Fallback C primitive executor called from wrapped llvmir_jit_prim_fallback_{0..4}_impl.
 * Resolves exact C function pointer directly from callee_m's primIndex (or externalPrimitiveTable
 * for prim 117) without touching lastMethodCacheProbeWrite! */
int32_t
llvmir_rt_jit_prim_fallback(LLVMIRHotState *st, char *arg_caller_ip, char *arg_sp, char *arg_fp,
                            Oop arg_callee_m, uint32_t arg_nargs)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t no_rsb = arg_nargs & 0x100U;
    arg_nargs &= 0xFFU;
    Oop caller_m = *(Oop *)(arg_fp - 8);
    void (*pf)(void) = NULL;
    uint32_t prim_idx = llvmir_extract_prim_index(arg_callee_m, 0);
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        g_jit_prof_pfb_total++;
        if (prim_idx < 600U) g_jit_prof_pfb_idx[prim_idx]++;
    }

    if (prim_idx == 117U) {
        if (OOP_IS_PTR(arg_callee_m)) {
            uint64_t hd = *(uint64_t *)((char *)(uintptr_t)arg_callee_m + 8);
            uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
            if (nlits > 0U) {
                Oop lit0 = *(Oop *)((char *)(uintptr_t)arg_callee_m + 16);
                if (OOP_IS_PTR(lit0)
                    && (((*(uint32_t *)(uintptr_t)lit0) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) == 2U
                    && *(uint8_t *)((char *)(uintptr_t)lit0 + 7) == 4U) {
                    Oop idx_o = *(Oop *)((char *)(uintptr_t)lit0 + 32);
                    if (OOP_IS_SMI(idx_o)) {
                        int64_t ext_i = SMI_VAL(idx_o);
                        if (ext_i > 0 && ext_i <= MaxExternalPrimitiveTableSize) {
                            pf = externalPrimitiveTable[ext_i - 1];
                        }
                    }
                }
            }
        }
    } else if (prim_idx > 0U && prim_idx <= MaxPrimitiveIndex) {
        pf = primitiveTable[prim_idx];
    }

    st->jitOutEntry = NULL;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_caller_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)caller_m;
    GIV(argumentCount)      = (sqInt)arg_nargs;
    GIV(newMethod)          = (usqInt)arg_callee_m;
    primitiveFunctionPointer = pf;
    GIV(primFailCode)       = 0;

    if (pf != NULL) {
        char *savedFP = arg_fp;
        char *savedSP = arg_sp + (uintptr_t)arg_nargs * 8;
        void *savedCallerFP = *(void **)savedFP;
        uint64_t fg = g_jit_stat_flushes;
        uint64_t ig = g_jit_method_inval_gen;
        uint64_t ss = g_jit_stat_scav_scans;
        pf();
        if ((!GIV(primFailCode) && !checkAllocFiller && GIV(nextProfileTick) <= 0
             && (GIV(framePointer) != savedFP || GIV(stackPointer) == savedSP))
            || llvmirAfterPrimitive(savedFP, savedSP)) {
            llvmir_write_out_state(st, 1);
            if (GIV(framePointer) == savedFP && GIV(stackPointer) == savedSP && GIV(instructionPointer) == arg_caller_ip) {
                if (!no_rsb && g_jit_stat_flushes == fg && g_jit_method_inval_gen == ig
                    && g_jit_stat_scav_scans == ss
                    && *(void **)savedFP == savedCallerFP && savedCallerFP != NULL) {
                    /* RSB-preserving leaf return: caller's hardware return address is
                     * still live & valid (zero flush/scavenge, savedFP not divorced to base). */
                    st->out_tos = *(Oop *)savedSP;
                    st->out_sp  = savedSP + 8;
                    return 4;
                }
                llvmir_jit_try_retmap_after_prim(st, arg_caller_ip);
                if (st->jitOutEntry) return 3;
            } else if (GIV(framePointer) != savedFP) {
                int allow_blk_comp = 0;
                if (prim_idx == 209U || prim_idx == 83U || prim_idx == 84U) {
                    Oop bm = st->out_method;
                    uint32_t bh = llvmir_jit_method_hints(bm);
                    if ((bh & LLVMIR_JIT_HINT_NEVER) == 0U) {
                        uint32_t bix = (uint32_t)(((uint64_t)bm >> 4) & LLVMIR_BLK_CNT_MASK);
                        if ((bh & LLVMIR_JIT_HINT_EAGER) != 0U
                            || ++g_jit_blk_cnts[bix] >= (uint32_t)LLVMIR_JIT_THRESHOLD) {
                            g_jit_blk_cnts[bix] = 0U;
                            allow_blk_comp = 1;
                        }
                    }
                }
                llvmir_jit_try_osr(st, allow_blk_comp);
                if (st->jitOutEntry) return 2;
            }
            return 0;
        }
    }

    interpretGeneric(LLVMIR_HE_ACTIVATE, 0);
    llvmir_write_out_state(st, 0);
    if (st->out_fp != arg_fp) {
        llvmir_jit_try_osr(st, 0);
        if (st->jitOutEntry) return 2;
    }
    return 0;
}

/* PIC miss handler: resolves send via methodCache / interpretGeneric, installs
 * pure-Smalltalk, quick-prim, direct RSB leaf prim, or FullBlockClosure stub
 * into the 4-way PIC (RW slab!), and returns resume mode (0=P1_S0, 1=P1_S1, 2=JIT_S0, 3=JIT_S1). */
int32_t
llvmir_rt_jit_pic_miss(LLVMIRHotState *st, char *arg_caller_ip, char *arg_sp, char *arg_fp,
                       Oop arg_method, Oop arg_selector)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    g_jit_stat_pic_misses++;
    uint64_t raw_tag = st->jitScratch0;
    uint32_t rtag = (uint32_t)raw_tag;
    int is_super = (raw_tag == 0x80000000ULL);
    LLVMIRPic *pic = (LLVMIRPic *)st->jitScratch1;
    uint32_t nargs = (uint32_t)GIV(argumentCount);

    st->jitOutEntry = NULL;

    /* Super-send PIC miss: verify receiver is unforwarded and resolve superclass tag
     * from arg_method's last literal (methodClass association -> superclass -> classIndex). */
    uint32_t rcvr_ci_for_ctx = rtag;
    if (is_super) {
        Oop rcvr_s = *(Oop *)(arg_sp + (size_t)nargs * 8U);
        uint32_t rci_s = (uint32_t)rcvr_s & 7U;
        if (rci_s == 0U) {
            rci_s = (*(uint32_t *)(uintptr_t)rcvr_s) & SPUR_CLASS_INDEX_MASK;
        }
        rcvr_ci_for_ctx = rci_s;
        uint32_t sup_tag = 0U;
        if (rci_s != SPUR_FWD_PUN && OOP_IS_PTR(arg_method)) {
            uint64_t hd = *(uint64_t *)((char *)(uintptr_t)arg_method + 8);
            Oop lit = *(Oop *)((char *)(uintptr_t)arg_method + 8 + (size_t)(hd & 0x3FFF8ULL));
            if (OOP_IS_PTR(lit)) {
                uint32_t lh = *(uint32_t *)(uintptr_t)lit;
                if ((lh & SPUR_FWD_MASK) != 0U
                    && (((lh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) <= 5U)
                    && *(uint8_t *)((char *)(uintptr_t)lit + 7) >= 2U) {
                    Oop cl = *(Oop *)((char *)(uintptr_t)lit + 16);
                    if (cl != (Oop)GIV(nilObj) && OOP_IS_PTR(cl)
                        && ((*(uint32_t *)(uintptr_t)cl) & SPUR_FWD_MASK) != 0U
                        && *(uint8_t *)((char *)(uintptr_t)cl + 7) >= 1U) {
                        Oop sup = *(Oop *)((char *)(uintptr_t)cl + 8);
                        if (sup != (Oop)GIV(nilObj) && OOP_IS_PTR(sup)
                            && ((*(uint32_t *)(uintptr_t)sup) & SPUR_FWD_MASK) != 0U) {
                            sup_tag = (*(uint32_t *)((char *)(uintptr_t)sup + 4)) & SPUR_CLASS_INDEX_MASK;
                        }
                    }
                }
            }
        }
        if (sup_tag == 0U) {
            /* Forwarded receiver or non-standard superclass: execute exact bytecode via StackInterpreter */
            LLVMIRJitPicMeta *spm = llvmir_jit_find_pic_meta(llvmir_jit_find_method(arg_method), pic);
            GIV(framePointer)       = arg_fp;
            /* Restart at the first prefix byte: arg_caller_ip is the last byte of a 2..6-byte super send */
            GIV(instructionPointer) = spm
                ? (char *)(uintptr_t)arg_method
                      + ((*(uint64_t *)((char *)(uintptr_t)arg_method + 8)) & 0x3FFF8ULL) + 16U + spm->bc_off
                : arg_caller_ip - 1;
            GIV(stackPointer)       = arg_sp;
            GIV(method)             = (usqInt)arg_method;
            interpretGeneric(LLVMIR_HE_DISPATCH, 0);
            llvmir_write_out_state(st, 0);
            if (st->out_fp != arg_fp) {
                llvmir_jit_try_osr(st, 0);
                if (st->jitOutEntry) return 2;
            }
            return 0;
        }
        rtag = sup_tag;
    }

    /* Follow forwarded selector (e.g. after ByteSymbol>>pinInMemory / becomeForward:)
     * so we never hit a stale pre-forward methodCache entry keyed by the forwarder Oop. */
    if (__builtin_expect(OOP_IS_PTR(arg_selector)
                         && (((*(uint32_t *)(uintptr_t)arg_selector) & SPUR_FWD_MASK) == 0U), 0)) {
        while (OOP_IS_PTR(arg_selector)
               && (((*(uint32_t *)(uintptr_t)arg_selector) & SPUR_FWD_MASK) == 0U)) {
            arg_selector = *(Oop *)((char *)(uintptr_t)arg_selector + 8);
        }
    }

    /* 1. Try 3-probe methodCache first (avoids interpretGeneric on first PIC fill!) */
    sqIntptr_t *mc_hit = NULL;
    if (rtag != 0U && rtag != SPUR_FWD_PUN) {
        uint32_t h = LLVMIR_MCHASH((uint32_t)arg_selector, rtag);
        for (int p = 0; p < 3; p++) {
            uint32_t off = (h >> p) & MethodCacheMask;
            sqIntptr_t *e = &GIV(methodCache)[off];
            if ((Oop)e[MethodCacheSelector] == arg_selector && (uint32_t)e[MethodCacheClass] == rtag) {
                mc_hit = e;
                break;
            }
        }
    }

    if (mc_hit) {
        sqIntptr_t pf = mc_hit[MethodCachePrimFunction];
        Oop callee_m = (Oop)mc_hit[MethodCacheMethod];
        uint32_t *w = (uint32_t *)mc_hit;
        uint32_t ip_off = w[10];
        uint32_t nn = w[11];

        /* 1a. Pure Smalltalk method (no primitive): install into 4-way PIC + activate directly! */
        if (pf == 0 && nn < 254U && ip_off <= 65535U && ((w[12] >> 8) & 255U) == nargs) {
            if (__builtin_expect(g_jit_prof_enabled, 0)) {
                int all_full = (pic != NULL);
                if (pic) {
                    for (uint32_t pw = 0; pw < LLVMIR_PIC_WAYS; pw++) {
                        if (pic->ways[pw].class_tag == 0U || pic->ways[pw].class_tag == rtag) {
                            all_full = 0; break;
                        }
                    }
                }
                llvmir_jit_prof_record_pic_cat(all_full ? LLVMIR_PCAT_PURE_POLY : LLVMIR_PCAT_PURE_FILL);
                if (all_full) llvmir_jit_prof_record_prim(arg_selector, callee_m, 0, nargs, 1);
            }
            uint64_t flush_gen = g_jit_stat_flushes;
#ifdef LLVM_IR_AOT
            /* When a hot Pass 2 JIT caller calls an AOT callee via a PIC miss,
             * try Pass 2 JIT compilation first so the JIT caller gets direct
             * hardware call/ret RSB + monomorphic inline PICs (avoiding the
             * tierup_stub + pcMap-bsearch trampoline on every tiny call).
             * If Pass 2 JIT declines the method, keep Pass 3 AOT active! */
            void *aot_e0 = (((int32_t *)w)[13] < -1 && !llvmir_jit_in_code_arena((void *)mc_hit[7]))
                         ? (void *)mc_hit[7] : NULL;
            if (aot_e0 && ((w[13] & LLVMIR_AOT_W13_CNT_MASK) != 0U)) {
                LLVMIRJitMethod *jm_up = llvmir_jit_compile_method(callee_m);
                if (g_jit_stat_flushes != flush_gen) llvmir_sync_hot_state(st);
                if (jm_up && jm_up->code) {
                    mc_hit[7] = (sqIntptr_t)jm_up->code;
                    w[13] = 0U;
                    aot_e0 = NULL;
                } else {
                    /* Pinned or declined AOT method: zero countdown so subsequent misses don't re-probe! */
                    w[13] = LLVMIR_AOT_W13_FLAG | (w[13] & LLVMIR_AOT_W13_IDX_MASK);
                }
            }
            if (aot_e0) {
                uint32_t aidx_hit = w[13] & LLVMIR_AOT_W13_IDX_MASK;
                if (aidx_hit < g_aot_count) {
                    LLVMIR_AOT_SLOT(aidx_hit)->hits++;
                }
                uint32_t mt_ix = (uint32_t)(((uint64_t)callee_m >> 4) & LLVMIR_JIT_MTBL_MASK);
                g_jit_mtbl[mt_ix].method = callee_m;
                g_jit_mtbl[mt_ix].code = aot_e0;
                if (llvmir_oop_in_newspace(callee_m)) g_jit_has_newspace_refs = 1U;
                llvmir_jit_mark_seen(callee_m);
                if (pic && g_jit_stat_flushes == flush_gen) {
                    uint64_t packed_a = llvmir_jit_pack_arg_tags(arg_sp, nargs);
                    uint8_t evicted = 0U;
                    LLVMIRPicSlot *dst = llvmir_jit_pick_pic_slot(pic, rtag, &evicted);
                    dst->class_tag     = rtag;
                    dst->meta          = (nn & 0xFFU) | ((nargs & 0xFFU) << 8) | ((ip_off & 0xFFFFU) << 16);
                    dst->callee_method = callee_m;
                    dst->target_entry  = (void *)&llvmir_jit_callee_tierup_stub;
                    dst->reserved      = packed_a;
                    LLVMIRJitMethod *caller_jm = llvmir_jit_find_method(arg_method);
                    if (caller_jm) {
                        caller_jm->hot_score += 1U;
                        llvmir_jit_pic_meta_record(
                            caller_jm, llvmir_jit_find_pic_meta(caller_jm, pic),
                            rtag, packed_a, LLVMIR_PIC_STATE_MONO_PURE, callee_m, 0, evicted);
                    }
                }
                Oop rcvr = *(Oop *)(arg_sp + (size_t)nargs * 8U);
                Oop nil_v = (Oop)GIV(nilObj);
                char *sp1 = arg_sp - 48;
                *(char **)(sp1 + 40) = arg_caller_ip;
                *(char **)(sp1 + 32) = arg_fp;
                *(Oop   *)(sp1 + 24) = callee_m;
                *(Oop   *)(sp1 + 16) = nil_v;
                *(uint64_t *)(sp1 + 8) = (uint64_t)(1U | (nargs << 8));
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
                    return st->jitOutEntry ? 2 : 0;
                }
                st->out_ip      = new_ip;
                st->out_sp      = sp2;
                st->out_fp      = new_fp;
                st->out_method  = callee_m;
                st->jitOutEntry = aot_e0;
                return 2;
            }
#endif
            LLVMIRJitMethod *jm = llvmir_jit_find_method(callee_m);
            int callee_already_compiled = (jm != NULL);
            if (!jm && ((int32_t *)w)[13] > 0) {
                if (--((int32_t *)w)[13] == 0) {
                    jm = llvmir_jit_compile_method(callee_m);
                    if (g_jit_stat_flushes != flush_gen) llvmir_sync_hot_state(st);
                    if (jm) mc_hit[7] = (sqIntptr_t)jm->code;
                    else ((int32_t *)w)[13] = -1;
                }
            }
            if (callee_already_compiled && jm && jm->valid) {
                jm->hot_score += 2U;
            }
#ifdef LLVM_IR_AOT
            if (jm && jm->valid) {
                llvmir_jit_record_call_types(jm, nargs, arg_sp);
                if (!callee_already_compiled || (uint32_t)(jm->hot_score - jm->snapshotted_score) >= 32U) {
                    llvmir_p2_telemetry_snapshot_method(jm);
                }
            }
#endif
            /* Only write to caller's PIC if compilation did not reset the arena! */
            if (pic && g_jit_stat_flushes == flush_gen) {
                uint64_t packed_a = llvmir_jit_pack_arg_tags(arg_sp, nargs);
                uint8_t evicted = 0U;
                LLVMIRPicSlot *dst = llvmir_jit_pick_pic_slot(pic, rtag, &evicted);
                dst->class_tag     = rtag;
                dst->meta          = (nn & 0xFFU) | ((nargs & 0xFFU) << 8) | ((ip_off & 0xFFFFU) << 16);
                dst->callee_method = callee_m;
                dst->target_entry  = jm ? (void *)jm->jit_entry : (void *)&llvmir_jit_callee_tierup_stub;
                dst->reserved      = packed_a;
                if (!jm) {
                    if (g_jit_pending_pic_cnt < LLVMIR_JIT_MAX_PENDING_PICS) {
                        g_jit_pending_pics[g_jit_pending_pic_cnt++] = dst;
                    } else {
                        g_jit_pending_pic_overflow = 1U;
                    }
                }
                if (llvmir_oop_in_newspace(callee_m)) g_jit_has_newspace_refs = 1U;
                llvmir_jit_mark_seen(callee_m);
                LLVMIRJitMethod *caller_jm = llvmir_jit_find_method(arg_method);
                if (caller_jm) {
                    caller_jm->hot_score += 1U;
#ifdef LLVM_IR_AOT
                    llvmir_jit_pic_meta_record(
                        caller_jm, llvmir_jit_find_pic_meta(caller_jm, pic),
                        rtag, packed_a, LLVMIR_PIC_STATE_MONO_PURE, callee_m, 0, evicted);
#endif
                }
            }

            /* Push real StackPage frame & activate */
            Oop rcvr = *(Oop *)(arg_sp + (size_t)nargs * 8U);
            Oop nil_v = (Oop)GIV(nilObj);
            char *sp1 = arg_sp - 48;
            *(char **)(sp1 + 40) = arg_caller_ip;
            *(char **)(sp1 + 32) = arg_fp;
            *(Oop   *)(sp1 + 24) = callee_m;
            *(Oop   *)(sp1 + 16) = nil_v;
            *(uint64_t *)(sp1 + 8) = (uint64_t)(1U | (nargs << 8));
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
                if (jm && jm->valid && g_jit_stat_flushes == flush_gen && st->out_method == callee_m
                    && jm->num_pcs > 0U
                    && (intptr_t)st->out_ip - (intptr_t)callee_m == (intptr_t)jm->pcs[0].bc_off
                    && !jm->pcs[0].is_send && jm->pcs[0].in_tos == 0U) {
                    st->jitOutEntry = jm->code + jm->pcs[0].code_off;
                    g_jit_stat_osr_entries++;
                    jm->osr_count++;
                    jm->hot_score += 32U;
#ifdef LLVM_IR_AOT
                    llvmir_p2_telemetry_snapshot_method(jm);
#endif
                    return 2;
                }
                llvmir_jit_try_osr(st, 0);
                return st->jitOutEntry ? 2 : 0;
            }
            st->out_ip     = new_ip;
            st->out_sp     = sp2;
            st->out_fp     = new_fp;
            st->out_method = callee_m;
            if (jm) {
                st->jitOutEntry = jm->code;
                return 2;
            }
            return 0;
        }

        /* 1b. Quick primitive (256..519, 0 args): install direct retq stub into 4-way PIC & return!
         * Never raw-load slots 0..2 of a Context (married frame slots require instVar:ofContext:). */
        if (pf > 0 && pf <= MaxQuickPrimitiveIndex && nargs == 0U
            && !((rtag == SPUR_CLASS_CONTEXT_IDX || rcvr_ci_for_ctx == SPUR_CLASS_CONTEXT_IDX) && pf >= 264 && pf <= 266)) {
            if (__builtin_expect(g_jit_prof_enabled, 0)) {
                llvmir_jit_prof_record_pic_cat((pf >= 256 && pf < 296) ? LLVMIR_PCAT_QUICK_LE295 : LLVMIR_PCAT_QUICK_GT295);
                if (pf >= 296) llvmir_jit_prof_record_prim(arg_selector, callee_m, pf, nargs, 1);
            }
            if (pic) {
                uint8_t evicted = 0U;
                if (pf >= 256 && pf < 296) {
                    LLVMIRPicSlot *dst = llvmir_jit_pick_pic_slot(pic, rtag, &evicted);
                    dst->class_tag     = rtag;
                    dst->meta          = LLVMIR_PIC_META_QUICK | (((uint32_t)pf & 0xFFFFU) << 16);
                    dst->callee_method = callee_m;
                    dst->target_entry  = llvmir_jit_quick_stubs[pf - 256];
                    if (llvmir_oop_in_newspace(callee_m)) g_jit_has_newspace_refs = 1U;
                    llvmir_jit_mark_seen(callee_m);
                }
                LLVMIRJitMethod *caller_jm = llvmir_jit_find_method(arg_method);
                if (caller_jm) {
                    caller_jm->hot_score += 1U;
#ifdef LLVM_IR_AOT
                    llvmir_jit_pic_meta_record(
                        caller_jm, llvmir_jit_find_pic_meta(caller_jm, pic),
                        rtag, 0ULL, LLVMIR_PIC_STATE_MONO_QUICK, callee_m, pf, evicted);
#endif
                }
            }

            Oop rcvr = *(Oop *)arg_sp;
            Oop qval;
            if (pf >= 264) qval = *(Oop *)((char *)(uintptr_t)rcvr + 8U + (size_t)(pf - 264) * 8U);
            else if (pf == 256) qval = rcvr;
            else if (pf == 257) qval = (Oop)GIV(trueObj);
            else if (pf == 258) qval = (Oop)GIV(falseObj);
            else if (pf == 259) qval = (Oop)GIV(nilObj);
            else qval = SMI_FROM((int64_t)(pf - 261));

            st->out_ip     = arg_caller_ip + 1;
            st->out_sp     = arg_sp + 8;
            st->out_fp     = arg_fp;
            st->out_method = arg_method;
            st->out_tos    = qval;
            uint32_t rix = llvmir_retmap_idx(arg_caller_ip);
            void *rpc = (g_jit_ret_map[rix].caller_ip == arg_caller_ip)
                ? g_jit_ret_map[rix].resume_pc
                : llvmir_rt_jit_return_miss(st, arg_caller_ip + 1, arg_method);
            if (rpc && rpc != (void *)&llvmir_jit_resume_p1_s1) {
                st->jitOutEntry = rpc;
                return 5;
            }
            return 1;
        }

        /* 1b-mm. VM-Native Multiple Dispatch (`primitiveMultiDispatch`):
         *   - Never install single-receiver ways[w] or llvmir_jit_prim_fallback_* on multi-dispatch!
         *   - Fast Path A: ORC native decision tree returns 1 -> resume caller JIT directly (return 5, zero frame push!).
         *   - Fast Path B: resolve target_m, record target_m + multi-arg tags into caller_jm->pic_meta,
         *                  and activate target_m directly (Pass 3 AOT / Pass 2 JIT / quick / C prim / Pass 1 — zero stub frame!). */
        if (pf == (sqIntptr_t)llvmir_prim_multi_dispatch) {
            uint64_t packed_a = llvmir_jit_pack_arg_tags(arg_sp, nargs);
            if (pic) {
                /* Ensure no single-arg PIC slot can falsely match rtag alone on varying arg0/arg1 */
                for (uint32_t pw = 0U; pw < LLVMIR_PIC_WAYS; pw++) {
                    if (pic->ways[pw].class_tag == rtag) {
                        pic->ways[pw].class_tag     = 0U;
                        pic->ways[pw].meta          = 0U;
                        pic->ways[pw].callee_method = 0;
                        pic->ways[pw].target_entry  = NULL;
                        pic->ways[pw].reserved      = 0ULL;
                    }
                }
            }

            LLVMIRJitMethod *caller_jm = llvmir_jit_find_method(arg_method);
            int want_telem_target = 0;
#ifdef LLVM_IR_AOT
            LLVMIRJitPicMeta *pm = caller_jm ? llvmir_jit_find_pic_meta(caller_jm, pic) : NULL;
            if (caller_jm && pm && (caller_jm->pic_epoch != g_aot_epoch || pm->state == LLVMIR_PIC_STATE_EMPTY)) {
                want_telem_target = 1;
            }
#endif
            LLVMIRMMJitDispatchResult mm_res;
            llvmir_mm_jit_dispatch(st, callee_m, arg_sp, nargs, want_telem_target, &mm_res);

            if (mm_res.mode == 1) {
                /* Fast Path A: ORC native decision tree returned direct Oop result (zero frame push!) */
                if (caller_jm) {
                    caller_jm->hot_score += 1U;
#ifdef LLVM_IR_AOT
                    if (pm) {
                        uint8_t st_kind = LLVMIR_PIC_STATE_MONO_PURE;
                        sqIntptr_t t_pf = 0;
                        if (mm_res.target_method != 0) {
                            uint32_t t_pidx = 0U;
                            t_pf = (sqIntptr_t)llvmir_mm_resolve_method_pf(mm_res.target_method, &t_pidx);
                            if (t_pf > 0 && t_pf <= MaxQuickPrimitiveIndex) st_kind = LLVMIR_PIC_STATE_MONO_QUICK;
                            else if (t_pf > MaxQuickPrimitiveIndex)         st_kind = LLVMIR_PIC_STATE_MONO_CPRIM;
                        }
                        llvmir_jit_pic_meta_record_ex(
                            caller_jm, pm, rtag, packed_a, st_kind,
                            mm_res.target_method, t_pf, 0U, mm_res.extra_pic_flags);
                    }
#endif
                }
                st->out_ip     = arg_caller_ip + 1;
                st->out_sp     = arg_sp + ((size_t)nargs + 1U) * 8U;
                st->out_fp     = arg_fp;
                st->out_method = arg_method;
                st->out_tos    = mm_res.direct_val;
                uint32_t rix = llvmir_retmap_idx(arg_caller_ip);
                void *rpc = (g_jit_ret_map[rix].caller_ip == arg_caller_ip)
                    ? g_jit_ret_map[rix].resume_pc
                    : llvmir_rt_jit_return_miss(st, arg_caller_ip + 1, arg_method);
                if (rpc && rpc != (void *)&llvmir_jit_resume_p1_s1) {
                    st->jitOutEntry = rpc;
                    return (*(void **)arg_fp != NULL) ? 5 : 3;
                }
                return 1;
            }

            if (mm_res.mode == 2 && OOP_IS_PTR(mm_res.target_method)) {
                /* Fast Path B: resolved target_m — record telemetry & activate target_m directly! */
                Oop target_m = mm_res.target_method;
                uint64_t thd = *(uint64_t *)((char *)(uintptr_t)target_m + 8U);
                uint32_t t_pidx = 0U;
                sqIntptr_t t_pf = (sqIntptr_t)llvmir_mm_resolve_method_pf(target_m, &t_pidx);
                uint8_t st_kind = LLVMIR_PIC_STATE_MONO_PURE;
                if (t_pf > 0 && t_pf <= MaxQuickPrimitiveIndex) st_kind = LLVMIR_PIC_STATE_MONO_QUICK;
                else if (t_pf > MaxQuickPrimitiveIndex)         st_kind = LLVMIR_PIC_STATE_MONO_CPRIM;

                if (caller_jm) {
                    caller_jm->hot_score += 1U;
#ifdef LLVM_IR_AOT
                    llvmir_jit_pic_meta_record_ex(
                        caller_jm, pm, rtag, packed_a, st_kind,
                        target_m, t_pf, 0U, mm_res.extra_pic_flags);
#endif
                }

                /* B1: Pure Smalltalk target_m (no primitive) -> direct Pass 2 JIT / Pass 3 AOT / Pass 1 frame push */
                uint32_t t_na = (uint32_t)((thd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
                if ((thd & SPUR_METHOD_HAS_PRIM_FLAG) == 0ULL && (thd >> 63) != 0ULL && t_na == nargs) {
                    uint32_t t_nt     = (uint32_t)((thd >> SPUR_METHOD_TEMP_SHIFT) & 63ULL);
                    uint32_t t_nn     = (t_nt > t_na) ? (t_nt - t_na) : 0U;
                    uint32_t t_ip_off = (uint32_t)(thd & 0x3FFF8ULL) + 16U;
                    uint64_t fg_mm    = g_jit_stat_flushes;

                    LLVMIRJitMethod *t_jm = llvmir_jit_find_method(target_m);
                    void *t_aot_e0 = NULL;
                    if (t_jm && t_jm->valid) {
                        t_jm->hot_score += 2U;
                    } else {
#ifdef LLVM_IR_AOT
                        int32_t aidx = llvmir_aot_lookup_index(target_m);
                        if (aidx >= 0) {
                            LLVMIRAotSlot *as = LLVMIR_AOT_SLOT((uint32_t)aidx);
                            if ((as->state == LLVMIR_AOT_SLOT_STATIC || as->state == LLVMIR_AOT_SLOT_LIVE)
                                && as->e.jit_e0 != NULL) {
                                as->hits++;
                                t_aot_e0 = as->e.jit_e0;
                            }
                        }
#endif
                        if (!t_aot_e0) {
                            uint32_t thints = llvmir_jit_method_hints(target_m);
                            if ((thints & LLVMIR_JIT_HINT_NEVER) == 0U) {
                                uint32_t bix = (uint32_t)(((uint64_t)target_m >> 4) & LLVMIR_BLK_CNT_MASK);
                                if ((thints & LLVMIR_JIT_HINT_EAGER) != 0U
                                    || ++g_jit_blk_cnts[bix] >= (uint32_t)LLVMIR_JIT_THRESHOLD) {
                                    g_jit_blk_cnts[bix] = 0U;
                                    t_jm = llvmir_jit_compile_method(target_m);
                                    if (g_jit_stat_flushes != fg_mm) llvmir_sync_hot_state(st);
                                }
                            }
                        }
#ifdef LLVM_IR_AOT
                        if (t_jm && t_jm->valid) {
                            llvmir_jit_record_call_types(t_jm, nargs, arg_sp);
                        }
#endif
                    }

                    Oop rcvr  = *(Oop *)(arg_sp + (size_t)nargs * 8U);
                    Oop nil_v = (Oop)GIV(nilObj);
                    char *sp1 = arg_sp - 48;
                    *(char **)(sp1 + 40) = arg_caller_ip;
                    *(char **)(sp1 + 32) = arg_fp;
                    *(Oop   *)(sp1 + 24) = target_m;
                    *(Oop   *)(sp1 + 16) = nil_v;
                    *(uint64_t *)(sp1 + 8) = (uint64_t)(1U | (nargs << 8));
                    *(Oop   *)(sp1 +  0) = rcvr;
                    char *sp2 = sp1;
                    for (uint32_t k = 0U; k < t_nn; k++) {
                        sp2 -= 8;
                        *(Oop *)sp2 = nil_v;
                    }
                    char *new_fp = sp1 + 32;
                    char *new_ip = (char *)(uintptr_t)target_m + t_ip_off;
                    if (sp2 < GIV(stackLimit)) {
                        GIV(framePointer)       = new_fp;
                        GIV(instructionPointer) = new_ip - 1;
                        GIV(stackPointer)       = sp2;
                        GIV(method)             = (usqInt)target_m;
                        PHARO_POLL_HEARTBEAT();
                        if (GIV(stackPointer) < GIV(stackLimit)) {
                            sqInt allowSwitch = canContextSwitchIfActivatingheader(
                                (sqInt)target_m, (sqInt)unsignedLongAt(target_m + 8));
                            handleStackOverflowOrEventAllowContextSwitch(allowSwitch);
                        }
                        llvmir_write_out_state(st, 1);
                        llvmir_jit_try_osr(st, 0);
                        return st->jitOutEntry ? 2 : 0;
                    }
                    st->out_ip     = new_ip;
                    st->out_sp     = sp2;
                    st->out_fp     = new_fp;
                    st->out_method = target_m;
                    if (t_jm && t_jm->valid && t_jm->code) {
                        st->jitOutEntry = t_jm->code;
                        return 2;
                    }
                    if (t_aot_e0) {
                        st->jitOutEntry = t_aot_e0;
                        return 2;
                    }
                    return 0;
                }

                /* B2: Quick primitive target_m (0 args, non-Context slots 264..266) -> zero frame push! */
                if (t_pf > 0 && t_pf <= MaxQuickPrimitiveIndex && nargs == 0U
                    && !((rtag == SPUR_CLASS_CONTEXT_IDX || rcvr_ci_for_ctx == SPUR_CLASS_CONTEXT_IDX)
                         && t_pf >= 264 && t_pf <= 266)) {
                    Oop rcvr = *(Oop *)arg_sp;
                    int qprim_ok = 1;
                    Oop qval = 0;
                    if (t_pf >= 264) {
                        uint64_t ivar_idx = (uint64_t)(t_pf - 264);
                        qprim_ok = 0;
                        if (rcvr != 0 && OOP_IS_PTR(rcvr)) {
                            uint32_t rh = *(uint32_t *)(uintptr_t)rcvr;
                            uint32_t rci = rh & SPUR_CLASS_INDEX_MASK;
                            uint32_t rfmt = (rh >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
                            if (rci != 0U && rci != SPUR_FWD_PUN
                                && rfmt >= 1U && rfmt <= 5U && rfmt != 2U) {
                                uint64_t rns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)rcvr + 7U);
                                if (rns == 255ULL) {
                                    rns = (*(uint64_t *)((char *)(uintptr_t)rcvr - 8U)) & 0x00FFFFFFFFFFFFFFULL;
                                }
                                if (ivar_idx < rns) {
                                    qval = *(Oop *)((char *)(uintptr_t)rcvr + 8U + (size_t)ivar_idx * 8U);
                                    qprim_ok = 1;
                                }
                            }
                        }
                    } else if (t_pf == 256) {
                        qval = rcvr;
                    } else if (t_pf == 257) {
                        qval = (Oop)GIV(trueObj);
                    } else if (t_pf == 258) {
                        qval = (Oop)GIV(falseObj);
                    } else if (t_pf == 259) {
                        qval = (Oop)GIV(nilObj);
                    } else {
                        qval = SMI_FROM((int64_t)(t_pf - 261));
                    }

                    if (qprim_ok) {
                        st->out_ip     = arg_caller_ip + 1;
                        st->out_sp     = arg_sp + 8;
                        st->out_fp     = arg_fp;
                        st->out_method = arg_method;
                        st->out_tos    = qval;
                        uint32_t rix = llvmir_retmap_idx(arg_caller_ip);
                        void *rpc = (g_jit_ret_map[rix].caller_ip == arg_caller_ip)
                            ? g_jit_ret_map[rix].resume_pc
                            : llvmir_rt_jit_return_miss(st, arg_caller_ip + 1, arg_method);
                        if (rpc && rpc != (void *)&llvmir_jit_resume_p1_s1) {
                            st->jitOutEntry = rpc;
                            return (*(void **)arg_fp != NULL) ? 5 : 3;
                        }
                        return 1;
                    }
                    /* Incompatible quick-prim instVar access -> activate stub fallback with 103 */
                    mm_res.mode      = 0;
                    mm_res.fail_code = 103;
                }

                if (mm_res.mode == 2) {
                    /* B3: C primitive or marker-primitive target_m -> execute directly without stub frame! */
                    void *savedCallerFP_mm = *(void **)arg_fp;
                    uint64_t fg_mm = g_jit_stat_flushes;
                    uint64_t ig_mm = g_jit_method_inval_gen;
                    uint64_t ss_mm = g_jit_stat_scav_scans;
                    char *savedFP_mm = arg_fp;
                    char *savedSP_mm = arg_sp + (size_t)nargs * 8U;

                    GIV(framePointer)       = arg_fp;
                    GIV(instructionPointer) = arg_caller_ip;
                    GIV(stackPointer)       = arg_sp;
                    GIV(method)             = (usqInt)arg_method;
                    GIV(argumentCount)      = (sqInt)nargs;
                    GIV(messageSelector)    = (sqInt)arg_selector;
                    GIV(newMethod)          = (usqInt)target_m;
                    primitiveFunctionPointer = (void (*)(void))t_pf;
                    GIV(primFailCode)       = 0;

                    if (t_pf > MaxQuickPrimitiveIndex) {
                        ((void (*)(void))t_pf)();
                        if ((!GIV(primFailCode) && !checkAllocFiller && GIV(nextProfileTick) <= 0
                             && (GIV(framePointer) != savedFP_mm || GIV(stackPointer) == savedSP_mm))
                            || llvmirAfterPrimitive(savedFP_mm, savedSP_mm)) {
                            llvmir_write_out_state(st, 1);
                            if (GIV(framePointer) == savedFP_mm && GIV(stackPointer) == savedSP_mm
                                && GIV(instructionPointer) == arg_caller_ip) {
                                llvmir_jit_try_retmap_after_prim(st, arg_caller_ip);
                                if (st->jitOutEntry) {
                                    if (g_jit_stat_flushes == fg_mm && g_jit_method_inval_gen == ig_mm
                                        && g_jit_stat_scav_scans == ss_mm
                                        && *(void **)arg_fp == savedCallerFP_mm && savedCallerFP_mm != NULL) {
                                        return 5;
                                    }
                                    return 3;
                                }
                                return 0;
                            }
                            if (GIV(framePointer) != savedFP_mm) {
                                llvmir_jit_try_osr(st, 0);
                                return st->jitOutEntry ? 2 : 0;
                            }
                            return 0;
                        }
                        /* target_m's own C primitive failed -> activate target_m's fallback bytecode! */
                        interpretGeneric(LLVMIR_HE_ACTIVATE, 0);
                        GIV(primFailCode) = 0;
                    } else {
                        interpretGeneric(LLVMIR_HE_EXECUTE, 0);
                        GIV(primFailCode) = 0;
                    }
                    llvmir_write_out_state(st, 0);
                    if (st->out_fp != arg_fp) {
                        llvmir_jit_try_osr(st, 0);
                        if (st->jitOutEntry) return 2;
                    }
                    return 0;
                }
            }

            /* mode == 0 (no applicable / ambiguous / invalid desc): activate stub_m fallback
             * directly with mm_res.fail_code in `<error: ec>` without re-running dispatch! */
            {
                st->jitOutEntry         = NULL;
                GIV(framePointer)       = arg_fp;
                GIV(instructionPointer) = arg_caller_ip;
                GIV(stackPointer)       = arg_sp;
                GIV(method)             = (usqInt)arg_method;
                GIV(argumentCount)      = (sqInt)nargs;
                GIV(messageSelector)    = (sqInt)arg_selector;
                GIV(newMethod)          = (usqInt)callee_m;
                GIV(primFailCode)       = (sqInt)(mm_res.fail_code ? mm_res.fail_code : 103);
                interpretGeneric(LLVMIR_HE_ACTIVATE, 0);
                llvmir_write_out_state(st, 0);
                if (st->out_fp != arg_fp) {
                    llvmir_jit_try_osr(st, 0);
                    if (st->jitOutEntry) return 2;
                }
                return 0;
            }
        }

        /* 1c. C primitive or primitive method: install direct RSB leaf/block/cprim stub into 4-way PIC! */
        if (__builtin_expect(g_jit_prof_enabled, 0)) {
            llvmir_jit_prof_record_pic_cat(LLVMIR_PCAT_C_PRIM);
            llvmir_jit_prof_record_prim(arg_selector, callee_m, pf, nargs, 1);
        }
        if (pic) {
            uint64_t packed_a = llvmir_jit_pack_arg_tags(arg_sp, nargs);
            uint8_t evicted = 0U;
            void *pstub = (is_super && (pf == (sqIntptr_t)primitiveFullClosureValue || pf == (sqIntptr_t)primitiveFullClosureValueNoContextSwitch))
                ? NULL
                : llvmir_jit_select_prim_stub(callee_m, pf, rtag, nargs, (w[12] >> 8) & 255U);
            if (pstub != NULL) {
                LLVMIRPicSlot *dst = llvmir_jit_pick_pic_slot(pic, rtag, &evicted);
                dst->class_tag     = rtag;
                dst->meta          = LLVMIR_PIC_META_QUICK | ((nargs & 0xFFU) << 8);
                dst->callee_method = callee_m;
                dst->target_entry  = pstub;
                dst->reserved      = packed_a;
                if (llvmir_oop_in_newspace(callee_m)) g_jit_has_newspace_refs = 1U;
                llvmir_jit_mark_seen(callee_m);
            }
            LLVMIRJitMethod *caller_jm = llvmir_jit_find_method(arg_method);
            if (caller_jm) {
                caller_jm->hot_score += 1U;
#ifdef LLVM_IR_AOT
                if (!(pf == (sqIntptr_t)primitiveExternalCall && llvmir_mm_peek_is_generic_stub(callee_m))) {
                    llvmir_jit_pic_meta_record(
                        caller_jm, llvmir_jit_find_pic_meta(caller_jm, pic),
                        rtag, packed_a, LLVMIR_PIC_STATE_MONO_CPRIM, callee_m, pf, evicted);
                }
#endif
            }
        }
        {
            void *savedCallerFP = *(void **)arg_fp;
            uint64_t fg = g_jit_stat_flushes;
            uint64_t ig = g_jit_method_inval_gen;
            uint64_t ss = g_jit_stat_scav_scans;
            llvmir_rt_call_prim(st, arg_caller_ip, arg_sp, arg_fp, arg_method, mc_hit, nargs);
            if (st->jitOutEntry) {
                if (st->out_fp == arg_fp && g_jit_stat_flushes == fg && g_jit_method_inval_gen == ig
                    && g_jit_stat_scav_scans == ss
                    && *(void **)arg_fp == savedCallerFP && savedCallerFP != NULL) {
                    return 5;
                }
                return 3;
            }
        }
        if (st->out_fp != arg_fp) {
            llvmir_jit_try_osr(st, 0);
            if (st->jitOutEntry) return 2;
        }
        return 0;
    }

    /* 2. Full methodCache miss: invoke StackInterpreter's send lookup */
    if (__builtin_expect(g_jit_prof_enabled, 0)) {
        llvmir_jit_prof_record_pic_cat(LLVMIR_PCAT_MC_MISS);
    }
    void *savedCallerFP2 = *(void **)arg_fp;
    uint64_t fg2 = g_jit_stat_flushes;
    uint64_t ig2 = g_jit_method_inval_gen;
    uint64_t ss2 = g_jit_stat_scav_scans;
    GIV(framePointer)       = arg_fp;
    GIV(instructionPointer) = arg_caller_ip;
    GIV(stackPointer)       = arg_sp;
    GIV(method)             = (usqInt)arg_method;
    GIV(messageSelector)    = (sqInt)arg_selector;
    GIV(argumentCount)      = (sqInt)nargs;
    interpretGeneric(LLVMIR_HE_SEND, (sqInt)rtag);
    llvmir_write_out_state(st, 0);

    /* If interpretGeneric activated a pure method we already compiled, enter JIT or AOT! */
    if (st->out_fp != arg_fp) {
        llvmir_jit_try_osr(st, 0);
        if (st->jitOutEntry) return 2;
#ifdef LLVM_IR_AOT
        char *nfp2 = st->out_fp;
        Oop nm2 = st->out_method;
        if (*(void **)nfp2 != NULL && *(uint8_t *)(nfp2 - 22) == 0U && *(uint8_t *)(nfp2 - 21) == 0U
            && OOP_IS_PTR(nm2)) {
            uint64_t hd2 = *(uint64_t *)((char *)(uintptr_t)nm2 + 8);
            uint32_t bcs2 = (uint32_t)(hd2 & 0x3FFF8ULL) + 16U;
            if (st->out_ip == (char *)(uintptr_t)nm2 + bcs2) {
                int32_t aidx2 = llvmir_aot_lookup_index(nm2);
                if (aidx2 >= 0) {
                    LLVMIRAotSlot *as2 = LLVMIR_AOT_SLOT((uint32_t)aidx2);
                    if ((as2->state == LLVMIR_AOT_SLOT_STATIC || as2->state == LLVMIR_AOT_SLOT_LIVE)
                        && as2->e.jit_e0 != NULL) {
                        as2->hits++;
                        st->jitOutEntry = as2->e.jit_e0;
                        return 2;
                    }
                }
            }
        }
#endif
    } else if (st->out_ip == arg_caller_ip + 1 && st->out_method == arg_method) {
        /* A leaf primitive succeeded in interpretGeneric -> resume caller in JIT! */
        llvmir_jit_try_retmap_after_prim(st, arg_caller_ip);
        if (st->jitOutEntry) {
            if (g_jit_stat_flushes == fg2 && g_jit_method_inval_gen == ig2
                && g_jit_stat_scav_scans == ss2
                && *(void **)arg_fp == savedCallerFP2 && savedCallerFP2 != NULL) {
                return 5;
            }
            return 3;
        }
    }
    return 0;
}

#endif /* PHARO_LLVMIR_JIT_PASS2_INC */
