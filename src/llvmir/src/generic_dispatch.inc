/* generic_dispatch.inc - VM-native multiple dispatch engine for Spur64 SistaV1.
 *
 * Included into runtime_bridge.inc ahead of llvmir_simd_resolve_named_prim().
 * Compiles on both native (x86-64 / AArch64) and Emscripten WebAssembly with
 * zero runtime LLVM dependency, while offering O(1) Tier-3 ORC decision-tree
 * hooks when LLVM_IR_AOT is enabled on native builds.
 */
#ifndef PHARO_LLVMIR_GENERIC_DISPATCH_INC
#define PHARO_LLVMIR_GENERIC_DISPATCH_INC

#define LLVMIR_MM_MAGIC           0x47445631LL /* 'GDV1' */
#define LLVMIR_MM_DESC_SLOTS      11ULL
#define LLVMIR_MM_RULE_SLOTS      8ULL
#define LLVMIR_MM_MAX_ARITY       32U
#define LLVMIR_MM_MAX_RULES_STACK 256U
#define LLVMIR_MM_PRED_MAX_DEPTH  4U

/* policyFlags bits on desc[2] */
#define LLVMIR_MM_POLICY_CLOS       (1U << 0)
#define LLVMIR_MM_POLICY_PREDICATES (1U << 1)
#define LLVMIR_MM_POLICY_TRAITS     (1U << 2)
#define LLVMIR_MM_POLICY_NEXT_METH  (1U << 3)

/* Primitive failure codes returned in stub error temp `ec` */
#define LLVMIR_MM_OK               0
#define LLVMIR_MM_ERR_NO_APPLICABLE 101
#define LLVMIR_MM_ERR_AMBIGUOUS     102
#define LLVMIR_MM_ERR_INVALID_DESC  103
#define LLVMIR_MM_ERR_NO_NEXT       104

/* Match kinds in rule[1] ByteArray */
#define LLVMIR_MM_KIND_WILDCARD 0U
#define LLVMIR_MM_KIND_EXACT    1U
#define LLVMIR_MM_KIND_SUBCLASS 2U
#define LLVMIR_MM_KIND_TRAIT    3U

/* Inline C shape/value predicate opcodes in rule[4][0] */
#define LLVMIR_MM_PRED_BYTE_SIZE_GE 1LL
#define LLVMIR_MM_PRED_BYTE_SIZE_LT 2LL
#define LLVMIR_MM_PRED_SLOT_SIZE_GE 3LL
#define LLVMIR_MM_PRED_SLOT_SIZE_LT 4LL
#define LLVMIR_MM_PRED_SMI_RANGE    5LL
#define LLVMIR_MM_PRED_VALUE_EQ     6LL
#define LLVMIR_MM_PRED_NON_EMPTY    7LL
#define LLVMIR_MM_PRED_AND_ALL      8LL

/* =========================================================================
 * Telemetry & Compact 1024-entry GC-Safe Multi-Method Cache (512 x 2-way sets, 48 KB)
 * ========================================================================= */
#define LLVMIR_MM_CACHE_ENTRIES 1024U
#define LLVMIR_MM_CACHE_SETS    (LLVMIR_MM_CACHE_ENTRIES / 2U)
#define LLVMIR_MM_CACHE_MASK    (LLVMIR_MM_CACHE_SETS - 1U)

typedef struct LLVMIRMMCacheEntry {
    Oop      stub_method;   /* 0 = empty */
    Oop      target_method;
    uint64_t desc_epoch;
    uint32_t rcvr_tag;
    uint32_t arg0_tag;
    uint32_t arg1_tag;
    uint32_t arg2_tag;
    uint32_t rule_idx;      /* 1-based rule index in rulesArray, or 0 for fallbackMethod */
    uint32_t pad;
} LLVMIRMMCacheEntry;

static LLVMIRMMCacheEntry g_mm_cache[LLVMIR_MM_CACHE_ENTRIES];
static sqInt              g_mm_cache_scav       = -1;
static sqInt              g_mm_cache_fgc        = -1;
static uint64_t           g_mm_cache_become_ep  = 0ULL;
static uint64_t           g_mm_cache_aot_epoch  = 0ULL;
static uint32_t           g_mm_active_entries   = 0U;
static uint8_t            g_mm_cache_has_young  = 0U;
#ifndef LLVM_IR_AOT
static uint64_t           g_mm_local_epoch      = 1ULL;
#endif

static uint64_t g_mm_stat_cache_hits      = 0ULL;
static uint64_t g_mm_stat_cache_misses    = 0ULL;
static uint64_t g_mm_stat_resolves        = 0ULL;
static uint64_t g_mm_stat_orc_direct_hits = 0ULL;
static uint64_t g_mm_stat_orc_index_hits  = 0ULL;
static uint64_t g_mm_stat_ambiguous       = 0ULL;
static uint64_t g_mm_stat_not_found       = 0ULL;
static uint64_t g_mm_stat_cache_flushes   = 0ULL;

/* Cached Spur64 CompiledMethod classIndex & root Object/ProtoObject class Oops */
static uint32_t g_mm_cm_class_idx   = 0U;
static Oop      g_mm_object_cls     = 0;
static Oop      g_mm_proto_cls      = 0;
static uint64_t g_mm_cls_become_ep  = 0ULL;
static sqInt    g_mm_cls_scav       = -1;
static sqInt    g_mm_cls_fgc        = -1;

#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
/* Compact 1024-entry open-addressed ORC dispatcher table (32 KB BSS instead of 1.5 MB).
 * Supports arbitrary positive dispatcher_id (1..65535+) and binds each entry to
 * (dispatcher_id, desc_epoch, sig_hash) to reject ID collisions across generics. */
#define LLVMIR_MM_ORC_HTAB_SIZE       1024U
#define LLVMIR_MM_ORC_HTAB_MASK       (LLVMIR_MM_ORC_HTAB_SIZE - 1U)
#define LLVMIR_MM_ORC_STATE_EMPTY     0U
#define LLVMIR_MM_ORC_STATE_ACTIVE    1U
#define LLVMIR_MM_ORC_STATE_TOMBSTONE 2U

typedef struct LLVMIRMMOrcEntry {
    LLVMIRGenericOrcFn fn;
    uint64_t           desc_epoch;
    uint32_t           dispatcher_id;
    uint32_t           unit_id;
    uint32_t           sig_hash;  /* non-zero FNV-1a signature of (selector, arity, policy, num_rules); 0 = unbound */
    uint16_t           arity;
    uint16_t           state;
} LLVMIRMMOrcEntry;

static LLVMIRMMOrcEntry g_mm_orc_dispatchers[LLVMIR_MM_ORC_HTAB_SIZE];
static uint32_t         g_mm_orc_active_cnt = 0U;
static uint32_t         g_mm_orc_used_cnt   = 0U;
static LLVMIRHotState   g_mm_orc_hot_state __attribute__((aligned(64)));
static uint64_t         g_mm_orc_hs_gen = 0ULL;
static sqInt            g_mm_orc_hs_fgc = -1;

static inline LLVMIRHotState *
llvmir_mm_get_orc_hot_state(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (__builtin_expect(g_mm_orc_hs_gen != g_hot_state_gen
                         || g_mm_orc_hs_fgc != GIV(statFullGCs), 0)) {
        llvmir_fill_hot_state_full(&g_mm_orc_hot_state);
        g_mm_orc_hs_gen = g_hot_state_gen;
        g_mm_orc_hs_fgc = GIV(statFullGCs);
    } else if (GIV(specialObjectsOop)) {
        g_mm_orc_hot_state.specialSelectorsOop =
            (Oop)(*(usqInt *)((char *)(uintptr_t)GIV(specialObjectsOop) + 8U + SpecialSelectors * 8U));
    }
    return &g_mm_orc_hot_state;
}

static inline uint32_t
llvmir_mm_orc_slot_hash(uint32_t dispatcher_id)
{
    uint32_t h = dispatcher_id * 0x9E3779B9U;
    h ^= (h >> 16);
    return h & LLVMIR_MM_ORC_HTAB_MASK;
}
#endif /* !__EMSCRIPTEN__ && LLVM_IR_AOT */

static inline uint64_t
llvmir_mm_current_epoch(void)
{
#ifdef LLVM_IR_AOT
    return g_aot_epoch;
#else
    return g_mm_local_epoch;
#endif
}

static inline int
llvmir_mm_oop_is_young(Oop o)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    return (o != 0 && OOP_IS_PTR(o)
            && (((uint64_t)o & GIV(memoryMap)->spaceMaskToUse) == GIV(memoryMap)->newSpaceMask)) ? 1 : 0;
}

static inline void
llvmir_mm_sync_cache_gc(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint64_t cur_ep = llvmir_mm_current_epoch();
    int major_change = (GIV(statFullGCs) != g_mm_cache_fgc
                        || g_become_epoch != g_mm_cache_become_ep
                        || cur_ep != g_mm_cache_aot_epoch);
    int scav_change  = (GIV(statScavenges) != g_mm_cache_scav);
    if (__builtin_expect(major_change || scav_change, 0)) {
        if (major_change || g_mm_cache_has_young) {
            if (g_mm_active_entries > 0U) {
                memset(g_mm_cache, 0, sizeof(g_mm_cache));
                g_mm_active_entries = 0U;
                g_mm_stat_cache_flushes++;
            }
            g_mm_cache_has_young = 0U;
        }
        g_mm_cache_scav      = GIV(statScavenges);
        g_mm_cache_fgc       = GIV(statFullGCs);
        g_mm_cache_become_ep = g_become_epoch;
        g_mm_cache_aot_epoch = cur_ep;
    }
}

static void
llvmir_mm_flush_cache_impl(int force_count)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
#ifndef LLVM_IR_AOT
    g_mm_local_epoch++;
#endif
    int had = (g_mm_active_entries > 0U);
    if (had) {
        memset(g_mm_cache, 0, sizeof(g_mm_cache));
        g_mm_active_entries = 0U;
    }
    g_mm_cache_has_young = 0U;
    g_mm_cache_scav      = GIV(statScavenges);
    g_mm_cache_fgc       = GIV(statFullGCs);
    g_mm_cache_become_ep = g_become_epoch;
    g_mm_cache_aot_epoch = llvmir_mm_current_epoch();
    if (had || force_count) {
        g_mm_stat_cache_flushes++;
    }
}

static void
llvmir_mm_flush_cache(void)
{
    llvmir_mm_flush_cache_impl(0);
}

static void
llvmir_mm_fill_stats(uint64_t out_stats[9])
{
    llvmir_mm_sync_cache_gc();
    out_stats[0] = g_mm_stat_cache_hits;
    out_stats[1] = g_mm_stat_cache_misses;
    out_stats[2] = g_mm_stat_resolves;
    out_stats[3] = g_mm_stat_orc_direct_hits;
    out_stats[4] = g_mm_stat_orc_index_hits;
    out_stats[5] = g_mm_stat_ambiguous;
    out_stats[6] = g_mm_stat_not_found;
    out_stats[7] = (uint64_t)g_mm_active_entries;
    out_stats[8] = g_mm_stat_cache_flushes;
}

/* =========================================================================
 * Spur64 Forwarder-Safe Object Accessors, Class Hierarchy & Method Safety
 * ========================================================================= */
static inline Oop
llvmir_mm_follow_fwd(Oop o)
{
    for (int hop = 0; hop < 8 && o != 0 && OOP_IS_PTR(o); hop++) {
        uint32_t ci = (*(uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
        if (ci != SPUR_FWD_PUN) break;
        o = *(Oop *)((char *)(uintptr_t)o + SPUR_BASE_HEADER_SIZE);
    }
    return o;
}

static inline int
llvmir_mm_oop_is_forwarded(Oop o)
{
    return (o != 0 && OOP_IS_PTR(o)
            && ((*(const uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK) == SPUR_FWD_PUN) ? 1 : 0;
}

static inline int
llvmir_mm_ptr_info(Oop *io_oop, uint32_t *out_ci, uint32_t *out_fmt, uint64_t *out_nslots)
{
    Oop o = llvmir_mm_follow_fwd(*io_oop);
    *io_oop = o;
    if (o == 0 || !OOP_IS_PTR(o)) return 0;
    uint32_t h = *(uint32_t *)(uintptr_t)o;
    uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
    if (ci == 0U || ci == SPUR_FWD_PUN) return 0;
    uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
    uint64_t ns = (uint64_t)*(uint8_t *)((char *)(uintptr_t)o + 7);
    if (ns == 255ULL) {
        ns = (*(uint64_t *)((char *)(uintptr_t)o - 8)) & 0x00FFFFFFFFFFFFFFULL;
    }
    if (out_ci) *out_ci = ci;
    if (out_fmt) *out_fmt = fmt;
    if (out_nslots) *out_nslots = ns;
    return 1;
}

static inline uint32_t
llvmir_mm_unforward_and_tag(Oop *io_oop)
{
    Oop o = *io_oop;
    uint32_t tag = (uint32_t)((UOop)o & SPUR_TAG_MASK);
    if (tag != 0U) {
        return tag;
    }
    o = llvmir_mm_follow_fwd(o);
    *io_oop = o;
    tag = (uint32_t)((UOop)o & SPUR_TAG_MASK);
    if (tag != 0U) {
        return tag;
    }
    if (o == 0) return 0U;
    return (*(uint32_t *)(uintptr_t)o) & SPUR_CLASS_INDEX_MASK;
}

static int
llvmir_mm_class_inherits_from(Oop sub_cls, Oop target_cls)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    target_cls = llvmir_mm_follow_fwd(target_cls);
    if (target_cls == 0 || target_cls == nil_oop || !OOP_IS_PTR(target_cls)) return 0;
    Oop cur = llvmir_mm_follow_fwd(sub_cls);
    for (int depth = 0; depth < 64 && cur != 0 && cur != nil_oop && OOP_IS_PTR(cur); depth++) {
        if (cur == target_cls) return 1;
        uint32_t cci = 0U, cfmt = 0U;
        uint64_t cns = 0ULL;
        if (!llvmir_mm_ptr_info(&cur, &cci, &cfmt, &cns) || cfmt > 5U || cns < 1ULL) {
            return 0;
        }
        cur = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)cur + 8U + SuperclassIndex * 8U));
    }
    return 0;
}

/* Discover & cache CompiledMethod's Spur64 classIndex plus Object and ProtoObject class Oops
 * directly from GIV(nilObj)'s class hierarchy (UndefinedObject -> Object -> ProtoObject -> nil)
 * and UndefinedObject's MethodDictionary. Refreshed on FullGC, Scavenge, or become:. */
static void
llvmir_mm_ensure_root_classes(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (__builtin_expect(g_mm_cm_class_idx != 0U
                         && g_mm_cls_become_ep == g_become_epoch
                         && g_mm_cls_scav == GIV(statScavenges)
                         && g_mm_cls_fgc == GIV(statFullGCs), 1)) {
        return;
    }
    Oop nil_oop = (Oop)GIV(nilObj);
    uint32_t nil_ci = 0U, nil_fmt = 0U;
    uint64_t nil_ns = 0ULL;
    Oop tmp_nil = nil_oop;
    if (!llvmir_mm_ptr_info(&tmp_nil, &nil_ci, &nil_fmt, &nil_ns)) {
        return;
    }
    Oop undef_cls = (Oop)classOrNilAtIndex((sqInt)nil_ci);
    uint32_t uci = 0U, ufmt = 0U;
    uint64_t uns = 0ULL;
    if (!llvmir_mm_ptr_info(&undef_cls, &uci, &ufmt, &uns) || ufmt > 5U || uns <= (uint64_t)InstanceSpecificationIndex) {
        return;
    }

    /* Walk UndefinedObject -> Object -> ProtoObject (0-instVar root classes) */
    Oop obj_cls   = 0;
    Oop proto_cls = 0;
    Oop sup = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)undef_cls + 8U + SuperclassIndex * 8U));
    for (int hop = 0; hop < 8 && sup != 0 && sup != nil_oop && OOP_IS_PTR(sup); hop++) {
        uint32_t sci = 0U, sfmt = 0U;
        uint64_t sns = 0ULL;
        if (!llvmir_mm_ptr_info(&sup, &sci, &sfmt, &sns) || sfmt > 5U || sns <= (uint64_t)InstanceSpecificationIndex) {
            break;
        }
        Oop spec = *(const Oop *)((const char *)(uintptr_t)sup + 8U + (size_t)InstanceSpecificationIndex * 8U);
        int zero_fixed = (OOP_IS_SMI(spec) && (SMI_VAL(spec) & 0xFFFFLL) == 0);
        Oop next_sup = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)sup + 8U + SuperclassIndex * 8U));
        if (zero_fixed) {
            if (obj_cls == 0) {
                obj_cls = sup;
            }
            proto_cls = sup;
        }
        sup = next_sup;
    }

    /* Extract CompiledMethod's classIndex from the first method in UndefinedObject (or Object) methodDict */
    uint32_t cm_ci = 0U;
    Oop probe_classes[2] = { undef_cls, obj_cls };
    for (int c = 0; c < 2 && cm_ci == 0U; c++) {
        Oop pcls = probe_classes[c];
        if (pcls == 0 || pcls == nil_oop) continue;
        Oop md = *(const Oop *)((const char *)(uintptr_t)pcls + 8U + MethodDictionaryIndex * 8U);
        uint32_t mdci = 0U, mdfmt = 0U;
        uint64_t mdns = 0ULL;
        if (!llvmir_mm_ptr_info(&md, &mdci, &mdfmt, &mdns) || mdfmt > 5U || mdns <= (uint64_t)MethodArrayIndex) {
            continue;
        }
        Oop marr = *(const Oop *)((const char *)(uintptr_t)md + 8U + MethodArrayIndex * 8U);
        uint32_t maci = 0U, mafmt = 0U;
        uint64_t mans = 0ULL;
        if (!llvmir_mm_ptr_info(&marr, &maci, &mafmt, &mans) || mafmt != 2U) {
            continue;
        }
        for (uint64_t i = 0ULL; i < mans; i++) {
            Oop m = *(const Oop *)((const char *)(uintptr_t)marr + 8U + i * 8U);
            uint32_t mci = 0U, mfmt = 0U;
            uint64_t mns = 0ULL;
            if (m != nil_oop && llvmir_mm_ptr_info(&m, &mci, &mfmt, &mns) && mfmt >= SPUR_FMT_FIRST_METHOD) {
                cm_ci = mci;
                break;
            }
        }
    }

    if (cm_ci != 0U) {
        g_mm_cm_class_idx  = cm_ci;
        g_mm_object_cls    = obj_cls;
        g_mm_proto_cls     = proto_cls;
        g_mm_cls_become_ep = g_become_epoch;
        g_mm_cls_scav      = GIV(statScavenges);
        g_mm_cls_fgc       = GIV(statFullGCs);
    }
}

/* Validate that *io_m is a genuine Spur64 CompiledMethod (NEVER a CompiledBlock!),
 * optionally checking numArgs == expected_nargs (when expected_nargs != 0xFFFFFFFFU). */
static inline int
llvmir_mm_is_valid_method(Oop *io_m, uint32_t expected_nargs, uint64_t *out_hdr)
{
    uint32_t ci = 0U, fmt = 0U;
    uint64_t ns = 0ULL;
    if (!llvmir_mm_ptr_info(io_m, &ci, &fmt, &ns)) return 0;
    if (fmt < SPUR_FMT_FIRST_METHOD || ns < 1ULL) return 0;
    uint64_t hd = *(const uint64_t *)((const char *)(uintptr_t)(*io_m) + 8U);
    if (!OOP_IS_SMI((Oop)hd)) return 0;
    uint32_t m_na = (uint32_t)((hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    if (expected_nargs != 0xFFFFFFFFU && m_na != expected_nargs) return 0;

    /* Reject CompiledBlocks:
     * 1) CompiledBlock's ultimate literal is its enclosing CompiledCode (`fmt >= 24`);
     * 2) CompiledBlock's class inherits from CompiledCode, NOT CompiledMethod. */
    uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if (1ULL + (uint64_t)nlits > ns) return 0;
    if (nlits > 0U) {
        Oop last_lit = llvmir_mm_follow_fwd(
            *(const Oop *)((const char *)(uintptr_t)(*io_m) + 16U + (size_t)(nlits - 1U) * 8U));
        if (last_lit != 0 && OOP_IS_PTR(last_lit)) {
            uint32_t lfmt = ((*(const uint32_t *)(uintptr_t)last_lit) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
            if (lfmt >= SPUR_FMT_FIRST_METHOD) {
                return 0;
            }
        }
    }

    llvmir_mm_ensure_root_classes();
    if (g_mm_cm_class_idx != 0U && ci != g_mm_cm_class_idx) {
        Oop m_cls  = (Oop)classOrNilAtIndex((sqInt)ci);
        Oop cm_cls = (Oop)classOrNilAtIndex((sqInt)g_mm_cm_class_idx);
        if (!llvmir_mm_class_inherits_from(m_cls, cm_cls)) {
            return 0;
        }
    }

    if (out_hdr) *out_hdr = hd;
    return 1;
}

/* Verify that runtime receiver `rcvr` is memory-layout compatible with `target_m`'s `methodClass`
 * (last literal of `target_m`, Association/ClassVariable value slot at +16):
 *   - If `methodClass` is `nil`, `Object`, or `ProtoObject` (0 instance variables), compatible;
 *   - If `rcvr`'s runtime class equals or inherits from `methodClass`, compatible;
 *   - Otherwise INCOMPATIBLE (prevents out-of-bounds instVar reads/writes on foreign receivers!). */
static int
llvmir_mm_receiver_compatible_with_method(Oop rcvr, Oop target_m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    uint64_t hd = 0ULL;
    if (!llvmir_mm_is_valid_method(&target_m, 0xFFFFFFFFU, &hd)) {
        return 0;
    }
    uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if (nlits == 0U) {
        return 1;
    }
    Oop assoc = llvmir_mm_follow_fwd(
        *(const Oop *)((const char *)(uintptr_t)target_m + 16U + (size_t)(nlits - 1U) * 8U));
    if (assoc == nil_oop) {
        return 1;
    }
    uint32_t aci = 0U, afmt = 0U;
    uint64_t ans = 0ULL;
    if (!llvmir_mm_ptr_info(&assoc, &aci, &afmt, &ans) || afmt > 5U || ans <= (uint64_t)ValueIndex) {
        return 0;
    }
    Oop mcls = llvmir_mm_follow_fwd(
        *(const Oop *)((const char *)(uintptr_t)assoc + 8U + (size_t)ValueIndex * 8U));
    if (mcls == nil_oop) {
        return 1;
    }
    uint32_t mci = 0U, mfmt = 0U;
    uint64_t mns = 0ULL;
    if (!llvmir_mm_ptr_info(&mcls, &mci, &mfmt, &mns) || mfmt > 5U) {
        return 0;
    }

    llvmir_mm_ensure_root_classes();
    if ((g_mm_object_cls != 0 && mcls == g_mm_object_cls)
        || (g_mm_proto_cls != 0 && mcls == g_mm_proto_cls)) {
        return 1;
    }

    uint32_t rtag = llvmir_mm_unforward_and_tag(&rcvr);
    if (rtag == 0U) {
        return 0;
    }
    Oop rcvr_cls = llvmir_mm_follow_fwd((Oop)classOrNilAtIndex((sqInt)rtag));
    if (rcvr_cls == 0 || rcvr_cls == nil_oop) {
        return 0;
    }
    if (rcvr_cls == mcls) {
        return 1;
    }
    return llvmir_mm_class_inherits_from(rcvr_cls, mcls);
}

static void (*llvmir_mm_resolve_method_pf(Oop target_m, uint32_t *out_prim_idx))(void)
{
    uint64_t hd = *(const uint64_t *)((const char *)(uintptr_t)target_m + 8U);
    if ((hd & SPUR_METHOD_HAS_PRIM_FLAG) == 0ULL) {
        if (out_prim_idx) *out_prim_idx = 0U;
        return NULL;
    }
    uint32_t bcs = (uint32_t)(hd & 0x3FFF8ULL) + 16U;
    const uint8_t *bc = (const uint8_t *)(uintptr_t)target_m + bcs;
    uint32_t pidx = (bc[0] == 248U) ? ((uint32_t)bc[1] | ((uint32_t)bc[2] << 8)) : 0U;
    if (out_prim_idx) *out_prim_idx = pidx;
    if (pidx == 0U || pidx > (uint32_t)MaxPrimitiveIndex) {
        return NULL;
    }
    if (pidx == 117U) {
        uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
        if (nlits > 0U) {
            Oop lit0 = *(const Oop *)((const char *)(uintptr_t)target_m + 16U);
            uint32_t lci = 0U, lfmt = 0U;
            uint64_t lns = 0ULL;
            if (llvmir_mm_ptr_info(&lit0, &lci, &lfmt, &lns) && lfmt == 2U && lns >= 4ULL) {
                Oop idx_o = *(const Oop *)((const char *)(uintptr_t)lit0 + 32U);
                if (OOP_IS_SMI(idx_o)) {
                    int64_t ext_i = SMI_VAL(idx_o);
                    if (ext_i > 0 && ext_i <= MaxExternalPrimitiveTableSize
                        && externalPrimitiveTable[ext_i - 1] != NULL) {
                        return (void (*)(void))externalPrimitiveTable[ext_i - 1];
                    }
                    if (ext_i < 0) {
                        return NULL;
                    }
                }
            }
        }
    }
    return (void (*)(void))primitiveTable[pidx];
}

/* =========================================================================
 * Descriptor & Rule Parsing
 * ========================================================================= */
typedef struct LLVMIRMMStubDesc {
    Oop             stub_method;
    Oop             desc_oop;
    uint32_t        arity;
    uint32_t        nargs;
    uint32_t        policy_flags;
    uint64_t        epoch;
    Oop             rules_array;
    uint32_t        num_rules;
    Oop             preorder_oop;
    const uint32_t *preorder_words;
    uint32_t        preorder_len;
    Oop             trait_tables_oop;
    uint32_t        trait_tables_len;
    Oop             selector_oop;
    Oop             owner_class_oop;
    Oop             fallback_method;
    uint32_t        dispatcher_id;
} LLVMIRMMStubDesc;

typedef struct LLVMIRMMRuleView {
    uint32_t        rule_idx; /* 1-based index in rulesArray */
    Oop             types_array;
    const uint8_t  *match_kinds;
    const uint32_t *start_tags;
    const uint32_t *span_tags;
    Oop             pred_spec;
    Oop             target_method;
    int64_t         specificity_hint;
} LLVMIRMMRuleView;

static int
llvmir_mm_peek_is_generic_stub(Oop method_oop)
{
    uint64_t m_hd = 0ULL;
    if (!llvmir_mm_is_valid_method(&method_oop, 0xFFFFFFFFU, &m_hd)) return 0;
    uint32_t nlits = (uint32_t)((m_hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if (nlits < 2U) return 0;
    Oop desc = *(const Oop *)((const char *)(uintptr_t)method_oop + 24U); /* literal 1 (0-based) */
    uint32_t dci = 0U, dfmt = 0U;
    uint64_t dns = 0ULL;
    if (!llvmir_mm_ptr_info(&desc, &dci, &dfmt, &dns)) return 0;
    if (dfmt != 2U || dns != LLVMIR_MM_DESC_SLOTS) return 0;
    Oop magic_o = *(const Oop *)((const char *)(uintptr_t)desc + 8U);
    return (OOP_IS_SMI(magic_o) && SMI_VAL(magic_o) == LLVMIR_MM_MAGIC) ? 1 : 0;
}

static int
llvmir_mm_parse_raw_desc(Oop stub_m, Oop desc, uint32_t m_na_or_any, LLVMIRMMStubDesc *out)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    uint32_t dci = 0U, dfmt = 0U;
    uint64_t dns = 0ULL;
    if (!llvmir_mm_ptr_info(&desc, &dci, &dfmt, &dns)) return 0;
    if (dfmt != 2U || dns != LLVMIR_MM_DESC_SLOTS) return 0;

    const Oop *slots = (const Oop *)((const char *)(uintptr_t)desc + 8U);
    if (!OOP_IS_SMI(slots[0]) || SMI_VAL(slots[0]) != LLVMIR_MM_MAGIC) return 0;
    if (!OOP_IS_SMI(slots[1]) || !OOP_IS_SMI(slots[2]) || !OOP_IS_SMI(slots[3])) return 0;

    int64_t arity_v  = SMI_VAL(slots[1]);
    int64_t policy_v = SMI_VAL(slots[2]);
    int64_t epoch_v  = SMI_VAL(slots[3]);
    if (arity_v < 1 || arity_v > (int64_t)LLVMIR_MM_MAX_ARITY || policy_v < 0 || epoch_v < 0) {
        return 0;
    }
    uint32_t m_na = (uint32_t)arity_v - 1U;
    if (m_na_or_any != 0xFFFFFFFFU && m_na != m_na_or_any) {
        return 0;
    }

    Oop rules_arr = slots[4];
    uint32_t rci = 0U, rfmt = 0U;
    uint64_t rns = 0ULL;
    if (!llvmir_mm_ptr_info(&rules_arr, &rci, &rfmt, &rns) || rfmt != 2U || rns > 65535ULL) {
        return 0;
    }

    /* Ensure LLVMIR_MM_POLICY_PREDICATES is always truthful even on hand-crafted descriptors
     * that omit policy bit 1 while containing predicated rules (H6 soundness). */
    uint32_t eff_policy = (uint32_t)policy_v;
    if ((eff_policy & LLVMIR_MM_POLICY_PREDICATES) == 0U && rns > 0ULL) {
        const Oop *rule_oops = (const Oop *)((const char *)(uintptr_t)rules_arr + 8U);
        for (uint64_t ri = 0ULL; ri < rns; ri++) {
            Oop ro = rule_oops[ri];
            uint32_t ro_ci = 0U, ro_fmt = 0U;
            uint64_t ro_ns = 0ULL;
            if (llvmir_mm_ptr_info(&ro, &ro_ci, &ro_fmt, &ro_ns)
                && ro_fmt == 2U && ro_ns == LLVMIR_MM_RULE_SLOTS) {
                Oop p_oop = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)ro + 8U + 4U * 8U));
                if (p_oop != nil_oop) {
                    eff_policy |= LLVMIR_MM_POLICY_PREDICATES;
                    break;
                }
            }
        }
    }

    Oop pre_oop = llvmir_mm_follow_fwd(slots[5]);
    const uint32_t *pre_words = NULL;
    uint32_t pre_len = 0U;
    if (pre_oop != nil_oop) {
        uint32_t pci = 0U, pfmt = 0U;
        uint64_t pns = 0ULL;
        if (!llvmir_mm_ptr_info(&pre_oop, &pci, &pfmt, &pns) || (pfmt != 10U && pfmt != 11U)) {
            return 0;
        }
        uint64_t wlen = (pns == 0ULL) ? 0ULL : ((pns << 1) - (uint64_t)(pfmt & 1U));
        pre_words = (const uint32_t *)((const char *)(uintptr_t)pre_oop + 8U);
        pre_len = (wlen > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)wlen;
    }

    Oop traits_oop = llvmir_mm_follow_fwd(slots[6]);
    uint32_t traits_len = 0U;
    if (traits_oop != nil_oop) {
        uint32_t tci = 0U, tfmt = 0U;
        uint64_t tns = 0ULL;
        if (!llvmir_mm_ptr_info(&traits_oop, &tci, &tfmt, &tns) || tfmt != 2U) {
            return 0;
        }
        traits_len = (tns > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)tns;
    }

    Oop fb_oop = llvmir_mm_follow_fwd(slots[9]);
    if (fb_oop != nil_oop) {
        if (!llvmir_mm_is_valid_method(&fb_oop, m_na, NULL)) {
            return 0;
        }
        /* H5: Reject generic stubs as fallbackMethod to prevent unbounded native recursion */
        if (llvmir_mm_peek_is_generic_stub(fb_oop)) {
            return 0;
        }
    }

    uint32_t disp_id = 0U;
    Oop disp_oop = slots[10];
    if (OOP_IS_SMI(disp_oop)) {
        int64_t dv = SMI_VAL(disp_oop);
        if (dv < 0 || dv > 65535) return 0;
        disp_id = (uint32_t)dv;
    } else if (llvmir_mm_follow_fwd(disp_oop) != nil_oop) {
        return 0;
    }

    out->stub_method      = stub_m;
    out->desc_oop         = desc;
    out->arity            = (uint32_t)arity_v;
    out->nargs            = m_na;
    out->policy_flags     = eff_policy;
    out->epoch            = (uint64_t)epoch_v;
    out->rules_array      = rules_arr;
    out->num_rules        = (uint32_t)rns;
    out->preorder_oop     = pre_oop;
    out->preorder_words   = pre_words;
    out->preorder_len     = pre_len;
    out->trait_tables_oop = traits_oop;
    out->trait_tables_len = traits_len;
    out->selector_oop     = llvmir_mm_follow_fwd(slots[7]);
    out->owner_class_oop  = llvmir_mm_follow_fwd(slots[8]);
    out->fallback_method  = fb_oop;
    out->dispatcher_id    = disp_id;
    return 1;
}

static int
llvmir_mm_parse_stub_desc(Oop stub_m, uint32_t expected_nargs, LLVMIRMMStubDesc *out)
{
    uint64_t m_hd = 0ULL;
    if (!llvmir_mm_is_valid_method(&stub_m, expected_nargs, &m_hd)) {
        return 0;
    }
    uint32_t m_na = (uint32_t)((m_hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    uint32_t nlits = (uint32_t)((m_hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
    if (nlits < 2U) return 0;

    Oop desc = *(const Oop *)((const char *)(uintptr_t)stub_m + 24U); /* literal 1 */
    return llvmir_mm_parse_raw_desc(stub_m, desc, m_na, out);
}

static int
llvmir_mm_parse_stub_or_desc(Oop stub_or_desc, LLVMIRMMStubDesc *out)
{
    if (llvmir_mm_parse_stub_desc(stub_or_desc, 0xFFFFFFFFU, out)) {
        return 1;
    }
    return llvmir_mm_parse_raw_desc(0, stub_or_desc, 0xFFFFFFFFU, out);
}

static int
llvmir_mm_parse_rule(const LLVMIRMMStubDesc *desc, uint32_t zero_based_r, LLVMIRMMRuleView *out)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    Oop rule = *(const Oop *)((const char *)(uintptr_t)desc->rules_array + 8U + (size_t)zero_based_r * 8U);
    uint32_t rci = 0U, rfmt = 0U;
    uint64_t rns = 0ULL;
    if (!llvmir_mm_ptr_info(&rule, &rci, &rfmt, &rns) || rfmt != 2U || rns != LLVMIR_MM_RULE_SLOTS) {
        return 0;
    }
    const Oop *rs = (const Oop *)((const char *)(uintptr_t)rule + 8U);
    uint32_t arity = desc->arity;

    /* Slot 0: typesArray */
    Oop types_arr = rs[0];
    uint32_t tci = 0U, tfmt = 0U;
    uint64_t tns = 0ULL;
    if (!llvmir_mm_ptr_info(&types_arr, &tci, &tfmt, &tns) || tfmt != 2U || tns != (uint64_t)arity) {
        return 0;
    }

    /* Slot 1: matchKinds ByteArray */
    Oop kinds_oop = rs[1];
    uint32_t kci = 0U, kfmt = 0U;
    uint64_t kns = 0ULL;
    if (!llvmir_mm_ptr_info(&kinds_oop, &kci, &kfmt, &kns) || kfmt < 16U || kfmt > 23U) {
        return 0;
    }
    uint64_t kbytes = (kns == 0ULL) ? 0ULL : ((kns << 3) - (uint64_t)(kfmt & 7U));
    if (kbytes < (uint64_t)arity) return 0;

    /* Slot 2: startTags WordArray */
    Oop starts_oop = rs[2];
    uint32_t sci = 0U, sfmt = 0U;
    uint64_t sns = 0ULL;
    if (!llvmir_mm_ptr_info(&starts_oop, &sci, &sfmt, &sns) || (sfmt != 10U && sfmt != 11U)) {
        return 0;
    }
    uint64_t swords = (sns == 0ULL) ? 0ULL : ((sns << 1) - (uint64_t)(sfmt & 1U));
    if (swords < (uint64_t)arity) return 0;

    /* Slot 3: spanTags WordArray */
    Oop spans_oop = rs[3];
    uint32_t pci = 0U, pfmt = 0U;
    uint64_t pns = 0ULL;
    if (!llvmir_mm_ptr_info(&spans_oop, &pci, &pfmt, &pns) || (pfmt != 10U && pfmt != 11U)) {
        return 0;
    }
    uint64_t pwords = (pns == 0ULL) ? 0ULL : ((pns << 1) - (uint64_t)(pfmt & 1U));
    if (pwords < (uint64_t)arity) return 0;

    /* Slot 4: predicateSpec (Array or nil) */
    Oop pred_oop = llvmir_mm_follow_fwd(rs[4]);
    if (pred_oop != nil_oop) {
        uint32_t prci = 0U, prfmt = 0U;
        uint64_t prns = 0ULL;
        if (!llvmir_mm_ptr_info(&pred_oop, &prci, &prfmt, &prns) || prfmt != 2U || prns < 2ULL) {
            return 0;
        }
    }

    /* Slot 5: targetMethod (must be CompiledMethod, NOT CompiledBlock and NOT a generic stub!) */
    Oop target_m = rs[5];
    if (!llvmir_mm_is_valid_method(&target_m, desc->nargs, NULL)) {
        return 0;
    }
    if (llvmir_mm_peek_is_generic_stub(target_m)) {
        return 0;
    }

    /* Slot 6: specificityHint */
    if (!OOP_IS_SMI(rs[6]) || SMI_VAL(rs[6]) < 0) {
        return 0;
    }

    out->rule_idx         = zero_based_r + 1U;
    out->types_array      = types_arr;
    out->match_kinds      = (const uint8_t *)((const char *)(uintptr_t)kinds_oop + 8U);
    out->start_tags       = (const uint32_t *)((const char *)(uintptr_t)starts_oop + 8U);
    out->span_tags        = (const uint32_t *)((const char *)(uintptr_t)spans_oop + 8U);
    out->pred_spec        = pred_oop;
    out->target_method    = target_m;
    out->specificity_hint = SMI_VAL(rs[6]);
    return 1;
}

#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
/* Compute a non-zero GC-invariant 32-bit FNV-1a signature binding an ORC decision tree
 * to its owning generic descriptor's (selector bytes, arity, policy, num_rules) (M3). */
static uint32_t
llvmir_mm_desc_orc_sig(const LLVMIRMMStubDesc *desc)
{
    uint32_t h = 2166136261U;
    h = (h ^ desc->arity) * 16777619U;
    h = (h ^ (desc->policy_flags & 7U)) * 16777619U;
    h = (h ^ desc->num_rules) * 16777619U;
    Oop sel = desc->selector_oop;
    uint32_t sci = 0U, sfmt = 0U;
    uint64_t sns = 0ULL;
    if (llvmir_mm_ptr_info(&sel, &sci, &sfmt, &sns) && sfmt >= 16U && sfmt <= 23U) {
        uint64_t blen = (sns == 0ULL) ? 0ULL : ((sns << 3) - (uint64_t)(sfmt & 7U));
        if (blen > 128ULL) blen = 128ULL;
        const uint8_t *bp = (const uint8_t *)(uintptr_t)sel + 8U;
        for (uint64_t i = 0ULL; i < blen; i++) {
            h = (h ^ (uint32_t)bp[i]) * 16777619U;
        }
    }
    return h | 1U;
}

static LLVMIRGenericOrcFn
llvmir_mm_orc_lookup(const LLVMIRMMStubDesc *desc)
{
    if (desc->dispatcher_id == 0U || g_mm_orc_active_cnt == 0U) {
        return NULL;
    }
    uint32_t mask = LLVMIR_MM_ORC_HTAB_MASK;
    uint32_t idx  = llvmir_mm_orc_slot_hash(desc->dispatcher_id);
    for (uint32_t probe = 0U; probe < LLVMIR_MM_ORC_HTAB_SIZE; probe++) {
        LLVMIRMMOrcEntry *e = &g_mm_orc_dispatchers[(idx + probe) & mask];
        if (e->state == LLVMIR_MM_ORC_STATE_EMPTY) {
            return NULL;
        }
        if (e->state == LLVMIR_MM_ORC_STATE_ACTIVE && e->dispatcher_id == desc->dispatcher_id) {
            if (e->fn == NULL || e->desc_epoch != desc->epoch) {
                return NULL;
            }
            uint32_t sig = llvmir_mm_desc_orc_sig(desc);
            if (e->sig_hash == 0U) {
                e->sig_hash = sig;
                e->arity    = (uint16_t)desc->arity;
            } else if (e->sig_hash != sig || e->arity != (uint16_t)desc->arity) {
                return NULL;
            }
            return e->fn;
        }
    }
    return NULL;
}
#endif /* !__EMSCRIPTEN__ && LLVM_IR_AOT */

/* =========================================================================
 * Type Matching (Exact / Subclass Preorder + Superclass Confirmation / Trait)
 * & All 8 Inline Shape/Value Predicates
 * ========================================================================= */
static int
llvmir_mm_logical_indexable_size(Oop o, int64_t *out_len)
{
    uint32_t ci = 0U, fmt = 0U;
    uint64_t ns = 0ULL;
    if (!llvmir_mm_ptr_info(&o, &ci, &fmt, &ns)) {
        return 0;
    }
    if (fmt == 2U) {
        *out_len = (int64_t)ns;
        return 1;
    }
    if (fmt == 3U || fmt == 4U) {
        uint64_t fixed = 0ULL;
        Oop cls = (Oop)classOrNilAtIndex((sqInt)ci);
        uint32_t cl_ci = 0U, cl_fmt = 0U;
        uint64_t cl_ns = 0ULL;
        if (llvmir_mm_ptr_info(&cls, &cl_ci, &cl_fmt, &cl_ns) && cl_fmt <= 5U
            && cl_ns > (uint64_t)InstanceSpecificationIndex) {
            Oop spec = *(const Oop *)((const char *)(uintptr_t)cls + 8U + (size_t)InstanceSpecificationIndex * 8U);
            if (OOP_IS_SMI(spec)) {
                fixed = (uint64_t)(SMI_VAL(spec) & 0xFFFFLL);
            }
        }
        *out_len = (ns >= fixed) ? (int64_t)(ns - fixed) : 0;
        return 1;
    }
    if (fmt == 9U) {
        *out_len = (int64_t)ns;
        return 1;
    }
    if (fmt == 10U || fmt == 11U) {
        *out_len = (ns == 0ULL) ? 0 : (int64_t)((ns << 1) - (uint64_t)(fmt & 1U));
        return 1;
    }
    if (fmt >= 12U && fmt <= 15U) {
        *out_len = (ns == 0ULL) ? 0 : (int64_t)((ns << 2) - (uint64_t)(fmt & 3U));
        return 1;
    }
    if (fmt >= 16U && fmt <= 23U) {
        *out_len = (ns == 0ULL) ? 0 : (int64_t)((ns << 3) - (uint64_t)(fmt & 7U));
        return 1;
    }
    return 0;
}

/* Returns 1 if matched, 0 if not matched, -1 if malformed predicate specification
 * (including AND_ALL nesting depth > 4 -> 103 LLVMIR_MM_ERR_INVALID_DESC, L3).
 * `depth` is 1-based matching Smalltalk `LLVMDispatchPredicate class>>depthOfSpec:`. */
static int
llvmir_mm_eval_predicate(Oop pred_oop, const Oop *args, uint32_t arity, uint32_t depth)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    pred_oop = llvmir_mm_follow_fwd(pred_oop);
    if (pred_oop == (Oop)GIV(nilObj)) {
        return 1;
    }
    if (depth > LLVMIR_MM_PRED_MAX_DEPTH) {
        return -1;
    }
    uint32_t pci = 0U, pfmt = 0U;
    uint64_t pns = 0ULL;
    if (!llvmir_mm_ptr_info(&pred_oop, &pci, &pfmt, &pns) || pfmt != 2U || pns < 2ULL) {
        return -1;
    }
    const Oop *ps = (const Oop *)((const char *)(uintptr_t)pred_oop + 8U);
    if (!OOP_IS_SMI(ps[0])) {
        return -1;
    }
    int64_t op = SMI_VAL(ps[0]);

    if (op == LLVMIR_MM_PRED_AND_ALL) {
        if (pns != 2ULL || depth >= LLVMIR_MM_PRED_MAX_DEPTH) {
            return -1;
        }
        Oop subs = ps[1];
        uint32_t sci = 0U, sfmt = 0U;
        uint64_t sns = 0ULL;
        if (!llvmir_mm_ptr_info(&subs, &sci, &sfmt, &sns) || sfmt != 2U || sns == 0ULL) {
            return -1;
        }
        const Oop *sub_elems = (const Oop *)((const char *)(uintptr_t)subs + 8U);
        int all_match = 1;
        for (uint64_t i = 0ULL; i < sns; i++) {
            int sub_rc = llvmir_mm_eval_predicate(sub_elems[i], args, arity, depth + 1U);
            if (sub_rc < 0) return -1;
            if (sub_rc == 0) all_match = 0;
        }
        return all_match;
    }

    if (!OOP_IS_SMI(ps[1])) return -1;
    int64_t arg_pos = SMI_VAL(ps[1]);
    if (arg_pos < 0 || (uint64_t)arg_pos >= (uint64_t)arity) {
        return -1;
    }
    Oop arg = args[arg_pos];

    switch (op) {
    case LLVMIR_MM_PRED_BYTE_SIZE_GE:
    case LLVMIR_MM_PRED_BYTE_SIZE_LT: {
        if (pns < 3ULL || !OOP_IS_SMI(ps[2])) return -1;
        int64_t bound = SMI_VAL(ps[2]);
        uint32_t aci = 0U, afmt = 0U;
        uint64_t ans = 0ULL;
        if (!llvmir_mm_ptr_info(&arg, &aci, &afmt, &ans) || afmt < 16U || afmt > 23U) {
            return 0;
        }
        int64_t bsz = (ans == 0ULL) ? 0 : (int64_t)((ans << 3) - (uint64_t)(afmt & 7U));
        return (op == LLVMIR_MM_PRED_BYTE_SIZE_GE) ? (bsz >= bound) : (bsz < bound);
    }
    case LLVMIR_MM_PRED_SLOT_SIZE_GE:
    case LLVMIR_MM_PRED_SLOT_SIZE_LT: {
        if (pns < 3ULL || !OOP_IS_SMI(ps[2])) return -1;
        int64_t bound = SMI_VAL(ps[2]);
        int64_t len = 0;
        if (!llvmir_mm_logical_indexable_size(arg, &len)) {
            return 0;
        }
        return (op == LLVMIR_MM_PRED_SLOT_SIZE_GE) ? (len >= bound) : (len < bound);
    }
    case LLVMIR_MM_PRED_SMI_RANGE: {
        if (pns < 4ULL || !OOP_IS_SMI(ps[2]) || !OOP_IS_SMI(ps[3])) return -1;
        if (!OOP_IS_SMI(arg)) return 0;
        int64_t val = SMI_VAL(arg);
        int64_t lo  = SMI_VAL(ps[2]);
        int64_t hi  = SMI_VAL(ps[3]);
        return (val >= lo && val <= hi) ? 1 : 0;
    }
    case LLVMIR_MM_PRED_VALUE_EQ: {
        if (pns < 3ULL) return -1;
        Oop expected = llvmir_mm_follow_fwd(ps[2]);
        return (arg == expected) ? 1 : 0;
    }
    case LLVMIR_MM_PRED_NON_EMPTY: {
        int64_t len = 0;
        if (!llvmir_mm_logical_indexable_size(arg, &len)) {
            return 0;
        }
        return (len > 0) ? 1 : 0;
    }
    default:
        return -1;
    }
}

/* Returns 1 if rule matches, 0 if no match, -1 if descriptor/rule is invalid */
static int
llvmir_mm_rule_matches(const LLVMIRMMStubDesc *desc, const LLVMIRMMRuleView *rule,
                       const Oop *args, const uint32_t *tags, int *io_saw_predicate)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    uint32_t arity = desc->arity;
    for (uint32_t p = 0U; p < arity; p++) {
        uint8_t kind = rule->match_kinds[p];
        uint32_t tag = tags[p];
        if (kind == LLVMIR_MM_KIND_WILDCARD) {
            continue;
        } else if (kind == LLVMIR_MM_KIND_EXACT) {
            uint32_t expected_ci = rule->start_tags[p];
            if (expected_ci != 0U) {
                if (tag != expected_ci) return 0;
            } else {
                Oop tcls = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)rule->types_array + 8U + (size_t)p * 8U));
                if (!OOP_IS_PTR(tcls) || tcls == nil_oop) return 0;
                uint32_t live_ci = (*(const uint32_t *)((const char *)(uintptr_t)tcls + 4U)) & SPUR_CLASS_INDEX_MASK;
                if (live_ci == 0U || tag != live_ci) return 0;
            }
        } else if (kind == LLVMIR_MM_KIND_SUBCLASS) {
            uint32_t start = rule->start_tags[p];
            uint32_t span  = rule->span_tags[p];
            if (desc->preorder_words != NULL && tag < desc->preorder_len && start != 0U) {
                uint32_t pre = desc->preorder_words[tag];
                if (pre != 0U && (uint32_t)(pre - start) > span) {
                    return 0;
                }
            }
            /* Confirm positive preorder hits (and unmapped classes) via superclass walk against
             * types_array[p] so a recycled Spur64 classIndex can never falsely match (M1).
             * Amortized to zero on hot loops by g_mm_cache! */
            Oop runtime_cls = (Oop)classOrNilAtIndex((sqInt)tag);
            Oop target_cls  = *(const Oop *)((const char *)(uintptr_t)rule->types_array + 8U + (size_t)p * 8U);
            if (!llvmir_mm_class_inherits_from(runtime_cls, target_cls)) {
                return 0;
            }
        } else if (kind == LLVMIR_MM_KIND_TRAIT) {
            uint32_t trait_id = rule->start_tags[p];
            if (desc->trait_tables_oop == nil_oop || trait_id == 0U || (trait_id - 1U) >= desc->trait_tables_len) {
                return 0;
            }
            Oop bitset = *(const Oop *)((const char *)(uintptr_t)desc->trait_tables_oop + 8U + (size_t)(trait_id - 1U) * 8U);
            uint32_t bci = 0U, bfmt = 0U;
            uint64_t bns = 0ULL;
            if (!llvmir_mm_ptr_info(&bitset, &bci, &bfmt, &bns) || bfmt < 16U || bfmt > 23U) {
                return 0;
            }
            uint64_t blen = (bns == 0ULL) ? 0ULL : ((bns << 3) - (uint64_t)(bfmt & 7U));
            const uint8_t *bptr = (const uint8_t *)((const char *)(uintptr_t)bitset + 8U);
            uint32_t byte_ix = tag >> 3;
            int trait_matched = ((uint64_t)byte_ix < blen && ((bptr[byte_ix] >> (tag & 7U)) & 1U) != 0U) ? 1 : 0;
            if (!trait_matched) {
                /* M1 trait slow path: when bitset[tag] is 0 or out-of-bounds (e.g. an unannounced
                 * anonymous subclass of a trait user), walk superclass up the Spur64 class chain
                 * checking each ancestor's classIndex against bitset (capped at 64 hops). */
                Oop cur_cls = llvmir_mm_follow_fwd((Oop)classOrNilAtIndex((sqInt)tag));
                for (int hop = 0; hop < 64 && cur_cls != 0 && cur_cls != nil_oop && OOP_IS_PTR(cur_cls); hop++) {
                    uint32_t cci = 0U, cfmt = 0U;
                    uint64_t cns = 0ULL;
                    if (!llvmir_mm_ptr_info(&cur_cls, &cci, &cfmt, &cns) || cfmt > 5U || cns < 1ULL) {
                        break;
                    }
                    cur_cls = llvmir_mm_follow_fwd(
                        *(const Oop *)((const char *)(uintptr_t)cur_cls + 8U + SuperclassIndex * 8U));
                    if (cur_cls == 0 || cur_cls == nil_oop || !OOP_IS_PTR(cur_cls)) {
                        break;
                    }
                    uint32_t anc_ci = (*(const uint32_t *)((const char *)(uintptr_t)cur_cls + 4U)) & SPUR_CLASS_INDEX_MASK;
                    if (anc_ci != 0U) {
                        uint32_t anc_byte = anc_ci >> 3;
                        if ((uint64_t)anc_byte < blen && ((bptr[anc_byte] >> (anc_ci & 7U)) & 1U) != 0U) {
                            trait_matched = 1;
                            break;
                        }
                    }
                }
                if (!trait_matched) {
                    return 0;
                }
            }
        } else {
            return -1;
        }
    }

    if (rule->pred_spec != nil_oop) {
        if (io_saw_predicate) *io_saw_predicate = 1;
        return llvmir_mm_eval_predicate(rule->pred_spec, args, arity, 1U);
    }
    return 1;
}

/* =========================================================================
 * Specificity & Dominance Ordering (Symmetric Julia/Cecil + CLOS Left-to-Right)
 * ========================================================================= */
static inline int
llvmir_mm_kind_rank(uint8_t kind)
{
    /* Lower rank = strictly more specific across distinct kinds:
     * exact (0) < subclass (1) < trait (2) < wildcard (3) */
    switch (kind) {
    case LLVMIR_MM_KIND_EXACT:    return 0;
    case LLVMIR_MM_KIND_SUBCLASS: return 1;
    case LLVMIR_MM_KIND_TRAIT:    return 2;
    default:                      return 3;
    }
}

/* Per-position comparison for two matching rules A and B at position p:
 *  -1 : A[p] is strictly more specific than B[p]
 *   0 : A[p] and B[p] are equally specific
 *  +1 : B[p] is strictly more specific than A[p]
 *   2 : A[p] and B[p] are incomparable (e.g. two distinct traits) */
static int
llvmir_mm_cmp_pos(const LLVMIRMMStubDesc *desc,
                  const LLVMIRMMRuleView *a,
                  const LLVMIRMMRuleView *b,
                  uint32_t p)
{
    uint8_t ka = a->match_kinds[p];
    uint8_t kb = b->match_kinds[p];
    if (ka != kb) {
        int ra = llvmir_mm_kind_rank(ka);
        int rb = llvmir_mm_kind_rank(kb);
        return (ra < rb) ? -1 : 1;
    }
    if (ka == LLVMIR_MM_KIND_WILDCARD) {
        return 0;
    }
    Oop ta = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)a->types_array + 8U + (size_t)p * 8U));
    Oop tb = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)b->types_array + 8U + (size_t)p * 8U));
    if (ka == LLVMIR_MM_KIND_EXACT) {
        if ((a->start_tags[p] != 0U && a->start_tags[p] == b->start_tags[p]) || ta == tb) {
            return 0;
        }
        return 2;
    }
    if (ka == LLVMIR_MM_KIND_TRAIT) {
        if ((a->start_tags[p] != 0U && a->start_tags[p] == b->start_tags[p]) || ta == tb) {
            return 0;
        }
        return 2;
    }
    /* Both are LLVMIR_MM_KIND_SUBCLASS */
    uint32_t sa = a->start_tags[p], pa = a->span_tags[p];
    uint32_t sb = b->start_tags[p], pb = b->span_tags[p];
    if (ta == tb || (desc->preorder_words != NULL && sa != 0U && sa == sb && pa == pb)) {
        return 0;
    }
    if (desc->preorder_words != NULL && sa != 0U && sb != 0U) {
        uint64_t end_a = (uint64_t)sa + (uint64_t)pa;
        uint64_t end_b = (uint64_t)sb + (uint64_t)pb;
        if (sa >= sb && end_a <= end_b) return -1;
        if (sb >= sa && end_b <= end_a) return 1;
        return 2;
    }
    if (llvmir_mm_class_inherits_from(ta, tb)) return -1;
    if (llvmir_mm_class_inherits_from(tb, ta)) return 1;
    return 2;
}

static int
llvmir_mm_dominates(const LLVMIRMMStubDesc *desc,
                    const LLVMIRMMRuleView *a,
                    const LLVMIRMMRuleView *b)
{
    uint32_t arity = desc->arity;
    if ((desc->policy_flags & LLVMIR_MM_POLICY_CLOS) != 0U) {
        /* CLOS left-to-right lexicographic comparison */
        for (uint32_t p = 0U; p < arity; p++) {
            int c = llvmir_mm_cmp_pos(desc, a, b, p);
            if (c == -1) return 1;
            if (c == 1 || c == 2) return 0;
        }
        return (a->specificity_hint > b->specificity_hint) ? 1 : 0;
    }

    /* Symmetric Julia/Cecil dominance */
    int any_strict = 0;
    for (uint32_t p = 0U; p < arity; p++) {
        int c = llvmir_mm_cmp_pos(desc, a, b, p);
        if (c == -1) {
            any_strict = 1;
        } else if (c != 0) {
            return 0;
        }
    }
    if (any_strict) return 1;
    return (a->specificity_hint > b->specificity_hint) ? 1 : 0;
}

static int
llvmir_mm_collect_matches(const LLVMIRMMStubDesc *desc,
                          const Oop *args,
                          const uint32_t *tags,
                          LLVMIRMMRuleView *buf,
                          uint32_t buf_cap,
                          uint32_t *out_count,
                          int *out_saw_pred)
{
    uint32_t m_cnt = 0U;
    int saw_pred = 0;
    for (uint32_t r = 0U; r < desc->num_rules; r++) {
        LLVMIRMMRuleView rv;
        if (!llvmir_mm_parse_rule(desc, r, &rv)) {
            return LLVMIR_MM_ERR_INVALID_DESC;
        }
        int mrc = llvmir_mm_rule_matches(desc, &rv, args, tags, &saw_pred);
        if (mrc < 0) {
            return LLVMIR_MM_ERR_INVALID_DESC;
        }
        if (mrc > 0) {
            if (m_cnt >= buf_cap) {
                return LLVMIR_MM_ERR_INVALID_DESC;
            }
            buf[m_cnt++] = rv;
        }
    }
    *out_count = m_cnt;
    if (out_saw_pred) *out_saw_pred = saw_pred;
    return LLVMIR_MM_OK;
}

/* Primary single-winner resolver (`llvmir_mm_resolve`):
 * Returns LLVMIR_MM_OK (0) with *out_target_method and *out_rule_idx (1-based, or 0 for fallback),
 * or LLVMIR_MM_ERR_{NO_APPLICABLE,AMBIGUOUS,INVALID_DESC}.
 * Enforces receiver / methodClass compatibility on every winning target & fallback (H3). */
static int
llvmir_mm_resolve(const LLVMIRMMStubDesc *desc,
                  const Oop *args,
                  const uint32_t *tags,
                  Oop *out_target_method,
                  uint32_t *out_rule_idx,
                  int *out_saw_pred)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    g_mm_stat_resolves++;

    LLVMIRMMRuleView stack_buf[LLVMIR_MM_MAX_RULES_STACK];
    LLVMIRMMRuleView *matches = stack_buf;
    uint32_t cap = LLVMIR_MM_MAX_RULES_STACK;
    if (desc->num_rules > cap) {
        matches = (LLVMIRMMRuleView *)malloc((size_t)desc->num_rules * sizeof(LLVMIRMMRuleView));
        if (!matches) return LLVMIR_MM_ERR_INVALID_DESC;
        cap = desc->num_rules;
    }

    uint32_t m_cnt = 0U;
    int rc = llvmir_mm_collect_matches(desc, args, tags, matches, cap, &m_cnt, out_saw_pred);
    if (rc != LLVMIR_MM_OK) {
        if (matches != stack_buf) free(matches);
        return rc;
    }

    if (m_cnt == 0U) {
        if (matches != stack_buf) free(matches);
        if (desc->fallback_method != (Oop)GIV(nilObj)) {
            if (!llvmir_mm_receiver_compatible_with_method(args[0], desc->fallback_method)) {
                return LLVMIR_MM_ERR_INVALID_DESC;
            }
            *out_target_method = desc->fallback_method;
            if (out_rule_idx) *out_rule_idx = 0U;
            return LLVMIR_MM_OK;
        }
        return LLVMIR_MM_ERR_NO_APPLICABLE;
    }

    if (m_cnt == 1U) {
        Oop winner = matches[0].target_method;
        uint32_t ridx = matches[0].rule_idx;
        if (matches != stack_buf) free(matches);
        if (!llvmir_mm_receiver_compatible_with_method(args[0], winner)) {
            return LLVMIR_MM_ERR_INVALID_DESC;
        }
        *out_target_method = winner;
        if (out_rule_idx) *out_rule_idx = ridx;
        return LLVMIR_MM_OK;
    }

    uint32_t best_i = 0U;
    uint32_t maximal_cnt = 0U;
    for (uint32_t i = 0U; i < m_cnt; i++) {
        int dominated = 0;
        for (uint32_t j = 0U; j < m_cnt; j++) {
            if (i != j && llvmir_mm_dominates(desc, &matches[j], &matches[i])) {
                dominated = 1;
                break;
            }
        }
        if (!dominated) {
            best_i = i;
            maximal_cnt++;
            if (maximal_cnt > 1U) {
                break;
            }
        }
    }

    if (maximal_cnt != 1U) {
        if (matches != stack_buf) free(matches);
        return LLVMIR_MM_ERR_AMBIGUOUS;
    }

    Oop winner = matches[best_i].target_method;
    uint32_t ridx = matches[best_i].rule_idx;
    if (matches != stack_buf) free(matches);
    if (!llvmir_mm_receiver_compatible_with_method(args[0], winner)) {
        return LLVMIR_MM_ERR_INVALID_DESC;
    }
    *out_target_method = winner;
    if (out_rule_idx) *out_rule_idx = ridx;
    return LLVMIR_MM_OK;
}

/* Order matching rules from most specific to least specific with strict tie detection (M2):
 *   - At every step, if != 1 undominated remaining candidates exist (e.g. incomparable
 *     maximal rules in symmetric mode, or equal-specificity rules in CLOS mode), returns
 *     LLVMIR_MM_ERR_AMBIGUOUS (102) instead of silently breaking ties by rule index!
 *   - When `stop_after_method != 0`, stops immediately after recording the unique next
 *     method following `stop_after_method` so callNextMethod only errors on ties at or
 *     above the reached step. */
static int
llvmir_mm_order_matches(const LLVMIRMMStubDesc *desc,
                        const Oop *args,
                        const uint32_t *tags,
                        Oop stop_after_method,
                        uint32_t *out_rule_indices,
                        Oop *out_methods,
                        uint32_t max_out,
                        uint32_t *out_count)
{
    LLVMIRMMRuleView stack_buf[LLVMIR_MM_MAX_RULES_STACK];
    uint8_t stack_used[LLVMIR_MM_MAX_RULES_STACK];
    LLVMIRMMRuleView *matches = stack_buf;
    uint8_t *used = stack_used;
    uint32_t cap = LLVMIR_MM_MAX_RULES_STACK;
    if (desc->num_rules > cap) {
        matches = (LLVMIRMMRuleView *)malloc((size_t)desc->num_rules * sizeof(LLVMIRMMRuleView));
        used    = (uint8_t *)malloc((size_t)desc->num_rules);
        if (!matches || !used) {
            if (matches != stack_buf) free(matches);
            if (used != stack_used) free(used);
            return LLVMIR_MM_ERR_INVALID_DESC;
        }
        cap = desc->num_rules;
    }

    uint32_t m_cnt = 0U;
    int rc = llvmir_mm_collect_matches(desc, args, tags, matches, cap, &m_cnt, NULL);
    if (rc != LLVMIR_MM_OK) {
        if (matches != stack_buf) free(matches);
        if (used != stack_used) free(used);
        return rc;
    }
    if (m_cnt > 0U) {
        memset(used, 0, m_cnt);
    }

    uint32_t written = 0U;
    int saw_stop_method = 0;
    for (uint32_t step = 0U; step < m_cnt && written < max_out; step++) {
        int32_t  pick        = -1;
        uint32_t maximal_cnt = 0U;
        for (uint32_t i = 0U; i < m_cnt; i++) {
            if (used[i]) continue;
            int dominated = 0;
            for (uint32_t j = 0U; j < m_cnt; j++) {
                if (i != j && !used[j] && llvmir_mm_dominates(desc, &matches[j], &matches[i])) {
                    dominated = 1;
                    break;
                }
            }
            if (!dominated) {
                pick = (int32_t)i;
                maximal_cnt++;
                if (maximal_cnt > 1U) {
                    break;
                }
            }
        }
        if (maximal_cnt != 1U || pick < 0) {
            if (matches != stack_buf) free(matches);
            if (used != stack_used) free(used);
            return LLVMIR_MM_ERR_AMBIGUOUS;
        }
        used[pick] = 1U;
        Oop picked_m = matches[pick].target_method;
        if (out_rule_indices) out_rule_indices[written] = matches[pick].rule_idx;
        if (out_methods)      out_methods[written]      = picked_m;
        written++;
        if (stop_after_method != 0) {
            if (saw_stop_method) {
                break;
            }
            if (picked_m == stop_after_method) {
                saw_stop_method = 1;
            }
        }
    }

    *out_count = written;
    if (matches != stack_buf) free(matches);
    if (used != stack_used) free(used);
    return LLVMIR_MM_OK;
}

/* =========================================================================
 * Multi-Method Cache Lookup & Insertion (2-way set-associative, 1024 entries)
 * ========================================================================= */
static inline uint32_t
llvmir_mm_cache_set_idx(Oop stub_m, uint32_t rtag, uint32_t a0, uint32_t a1, uint32_t a2)
{
    uint64_t h = ((uint64_t)stub_m >> 3) * 0x9E3779B97F4A7C15ULL;
    h ^= (uint64_t)rtag * 0xBF58476D1CE4E5B9ULL;
    h ^= ((uint64_t)a0 << 11) ^ ((uint64_t)a0 * 2654435761ULL);
    h ^= ((uint64_t)a1 << 23) ^ ((uint64_t)a2 << 35);
    h ^= (h >> 29);
    return (uint32_t)(h & LLVMIR_MM_CACHE_MASK);
}

static inline const LLVMIRMMCacheEntry *
llvmir_mm_cache_lookup(Oop stub_m, uint64_t desc_epoch,
                       uint32_t rtag, uint32_t a0, uint32_t a1, uint32_t a2)
{
    llvmir_mm_sync_cache_gc();
    uint32_t set_ix = llvmir_mm_cache_set_idx(stub_m, rtag, a0, a1, a2);
    const LLVMIRMMCacheEntry *w0 = &g_mm_cache[set_ix * 2U];
    if (w0->stub_method == stub_m && w0->desc_epoch == desc_epoch
        && w0->rcvr_tag == rtag && w0->arg0_tag == a0
        && w0->arg1_tag == a1 && w0->arg2_tag == a2) {
        /* H4 defense-in-depth: reject and flush if cached target_method or stub_method was forwarded */
        if (__builtin_expect(llvmir_mm_oop_is_forwarded(w0->target_method)
                             || llvmir_mm_oop_is_forwarded(w0->stub_method), 0)) {
            llvmir_mm_flush_cache();
            return NULL;
        }
        return w0;
    }
    const LLVMIRMMCacheEntry *w1 = w0 + 1;
    if (w1->stub_method == stub_m && w1->desc_epoch == desc_epoch
        && w1->rcvr_tag == rtag && w1->arg0_tag == a0
        && w1->arg1_tag == a1 && w1->arg2_tag == a2) {
        if (__builtin_expect(llvmir_mm_oop_is_forwarded(w1->target_method)
                             || llvmir_mm_oop_is_forwarded(w1->stub_method), 0)) {
            llvmir_mm_flush_cache();
            return NULL;
        }
        return w1;
    }
    return NULL;
}

static inline void
llvmir_mm_cache_insert(Oop stub_m, uint64_t desc_epoch,
                       uint32_t rtag, uint32_t a0, uint32_t a1, uint32_t a2,
                       Oop target_m, uint32_t rule_idx)
{
#ifdef LLVM_IR_AOT
    llvmir_aot_observe_eden_if_in_eden(stub_m);
    llvmir_aot_observe_eden_if_in_eden(target_m);
#endif
    llvmir_mm_sync_cache_gc();
    if (!g_mm_cache_has_young
        && (llvmir_mm_oop_is_young(stub_m) || llvmir_mm_oop_is_young(target_m))) {
        g_mm_cache_has_young = 1U;
    }
    uint32_t set_ix = llvmir_mm_cache_set_idx(stub_m, rtag, a0, a1, a2);
    LLVMIRMMCacheEntry *w0 = &g_mm_cache[set_ix * 2U];
    LLVMIRMMCacheEntry *w1 = w0 + 1;
    LLVMIRMMCacheEntry *dst = NULL;

    if (w0->stub_method == 0) {
        dst = w0;
        g_mm_active_entries++;
    } else if (w0->stub_method == stub_m && w0->rcvr_tag == rtag
               && w0->arg0_tag == a0 && w0->arg1_tag == a1 && w0->arg2_tag == a2) {
        dst = w0;
    } else if (w1->stub_method == 0) {
        dst = w1;
        g_mm_active_entries++;
    } else if (w1->stub_method == stub_m && w1->rcvr_tag == rtag
               && w1->arg0_tag == a0 && w1->arg1_tag == a1 && w1->arg2_tag == a2) {
        dst = w1;
    } else {
        *w1 = *w0;
        dst = w0;
    }

    dst->stub_method   = stub_m;
    dst->target_method = target_m;
    dst->desc_epoch    = desc_epoch;
    dst->rcvr_tag      = rtag;
    dst->arg0_tag      = a0;
    dst->arg1_tag      = a1;
    dst->arg2_tag      = a2;
    dst->rule_idx      = rule_idx;
    dst->pad           = 0U;
}

/* =========================================================================
 * Direct Target CompiledMethod Activation (Zero Stub Frame, Zero Side-Table!)
 * ========================================================================= */
static void
llvmir_mm_activate_in_interp(Oop target_m)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t prim_idx = 0U;
    void (*pf)(void) = llvmir_mm_resolve_method_pf(target_m, &prim_idx);

    GIV(newMethod) = (usqInt)target_m;
    primitiveFunctionPointer = pf;
    GIV(primFailCode) = 0;

    interpretGeneric(LLVMIR_HE_EXECUTE, 0);

    /* Always clear primFailCode (in case target_m had an `<error: ec>` primitive that failed
     * and activated target_m's fallback bytecode) and step instructionPointer back by 1 so
     * the outer primitive caller's +1 adjustment lands on exact bytecode 0 (or caller_ip+1). */
    GIV(primFailCode) = 0;
    GIV(instructionPointer) -= 1;
}

/* =========================================================================
 * Pass 2 JIT Fast-Path Support (called from llvmir_rt_jit_pic_miss)
 * ========================================================================= */
#ifdef LLVM_IR_JIT
static void
llvmir_mm_jit_dispatch(LLVMIRHotState *st, Oop stub_m, char *arg_sp,
                       uint32_t nargs, int want_target_for_telemetry,
                       LLVMIRMMJitDispatchResult *out)
{
    memset(out, 0, sizeof(*out));

    LLVMIRMMStubDesc desc;
    if (!llvmir_mm_parse_stub_desc(stub_m, nargs, &desc)) {
        out->mode      = 0;
        out->fail_code = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    uint32_t is_pred = ((desc.policy_flags & LLVMIR_MM_POLICY_PREDICATES) != 0U) ? 1U : 0U;
    out->extra_pic_flags = LLVMIR_PIC_FLAG_GENERIC | (is_pred ? LLVMIR_PIC_FLAG_PREDICATED : 0U);
    out->desc_epoch      = desc.epoch;

    /* Unforward stack arguments in-place so activated frames never see forwarded receivers/args */
    Oop args[LLVMIR_MM_MAX_ARITY];
    uint32_t tags[4] = { 0U, 0U, 0U, 0U };
    uint32_t all_tags[LLVMIR_MM_MAX_ARITY];
    for (uint32_t p = 0U; p < desc.arity; p++) {
        Oop *slot_p = (Oop *)(arg_sp + (size_t)(nargs - p) * 8U);
        uint32_t t = llvmir_mm_unforward_and_tag(slot_p);
        args[p]     = *slot_p;
        all_tags[p] = t;
        if (p < 4U) tags[p] = t;
    }

#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
    LLVMIRGenericOrcFn orc_fn = llvmir_mm_orc_lookup(&desc);
    if (orc_fn != NULL) {
        llvmir_sync_hot_state_fast(st);
        uint64_t orc_val = 0ULL;
        int32_t orc_rc = orc_fn((void *)st, arg_sp, nargs, &orc_val, (uint64_t)desc.desc_oop);
        if (orc_rc == 1) {
            g_mm_stat_orc_direct_hits++;
            out->mode       = 1;
            out->direct_val = (Oop)orc_val;
            if (want_target_for_telemetry) {
                Oop tm = 0;
                uint32_t ridx = 0U;
                int saw_p = 0;
                const LLVMIRMMCacheEntry *ce = (!is_pred && desc.arity <= 4U)
                    ? llvmir_mm_cache_lookup(desc.stub_method, desc.epoch, tags[0], tags[1], tags[2], tags[3])
                    : NULL;
                if (ce) {
                    out->target_method = ce->target_method;
                } else if (llvmir_mm_resolve(&desc, args, all_tags, &tm, &ridx, &saw_p) == LLVMIR_MM_OK) {
                    if (saw_p) out->extra_pic_flags |= LLVMIR_PIC_FLAG_PREDICATED;
                    out->target_method = tm;
                }
            }
            return;
        }
        if (orc_rc == 2 && orc_val >= 1ULL && orc_val <= (uint64_t)desc.num_rules) {
            LLVMIRMMRuleView rv;
            if (!llvmir_mm_parse_rule(&desc, (uint32_t)(orc_val - 1ULL), &rv)
                || !llvmir_mm_receiver_compatible_with_method(args[0], rv.target_method)) {
                out->mode      = 0;
                out->fail_code = LLVMIR_MM_ERR_INVALID_DESC;
                return;
            }
            g_mm_stat_orc_index_hits++;
            out->mode          = 2;
            out->target_method = rv.target_method;
            return;
        }
    }
#else
    (void)st;
    (void)want_target_for_telemetry;
#endif

    int cacheable = (!is_pred && desc.arity <= 4U);
    if (cacheable) {
        const LLVMIRMMCacheEntry *hit = llvmir_mm_cache_lookup(
            desc.stub_method, desc.epoch, tags[0], tags[1], tags[2], tags[3]);
        if (hit) {
            g_mm_stat_cache_hits++;
            out->mode          = 2;
            out->target_method = hit->target_method;
            return;
        }
        g_mm_stat_cache_misses++;
    }

    Oop target_m = 0;
    uint32_t rule_idx = 0U;
    int saw_pred = 0;
    int res = llvmir_mm_resolve(&desc, args, all_tags, &target_m, &rule_idx, &saw_pred);
    if (res != LLVMIR_MM_OK) {
        if (res == LLVMIR_MM_ERR_AMBIGUOUS) {
            g_mm_stat_ambiguous++;
        } else if (res == LLVMIR_MM_ERR_NO_APPLICABLE) {
            g_mm_stat_not_found++;
        } else {
            res = LLVMIR_MM_ERR_INVALID_DESC;
        }
        out->mode      = 0;
        out->fail_code = res;
        return;
    }
    if (saw_pred) {
        out->extra_pic_flags |= LLVMIR_PIC_FLAG_PREDICATED;
    } else if (cacheable) {
        llvmir_mm_cache_insert(desc.stub_method, desc.epoch,
                               tags[0], tags[1], tags[2], tags[3],
                               target_m, rule_idx);
    }

    out->mode          = 2;
    out->target_method = target_m;
}
#endif /* LLVM_IR_JIT */

/* =========================================================================
 * Stateless Lexical-Home `callNextMethod` Helpers (H1 + H2 + M5)
 * ========================================================================= */

/* Walk CompiledBlock outerCode (ultimate literal while fmt >= 24) to reach lexical home CompiledMethod. */
static Oop
llvmir_mm_lexical_home_of_code(Oop code_oop)
{
    Oop cur = llvmir_mm_follow_fwd(code_oop);
    for (int depth = 0; depth < 16 && cur != 0 && OOP_IS_PTR(cur); depth++) {
        uint32_t h = *(const uint32_t *)(uintptr_t)cur;
        uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
        if (ci == 0U || ci == SPUR_FWD_PUN) return 0;
        uint32_t fmt = (h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (fmt < SPUR_FMT_FIRST_METHOD) return 0;
        uint64_t hd = *(const uint64_t *)((const char *)(uintptr_t)cur + 8U);
        if (!OOP_IS_SMI((Oop)hd)) return 0;
        uint32_t nlits = (uint32_t)((hd >> 3) & SPUR_METHOD_NUMLITS_MASK);
        if (nlits == 0U) break;
        Oop last_lit = llvmir_mm_follow_fwd(
            *(const Oop *)((const char *)(uintptr_t)cur + 16U + (size_t)(nlits - 1U) * 8U));
        if (last_lit == 0 || !OOP_IS_PTR(last_lit)) break;
        uint32_t lfmt = ((*(const uint32_t *)(uintptr_t)last_lit) >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK;
        if (lfmt < SPUR_FMT_FIRST_METHOD) break;
        cur = last_lit;
    }
    return llvmir_mm_is_valid_method(&cur, 0xFFFFFFFFU, NULL) ? cur : 0;
}

static int
llvmir_mm_read_args_from_method_fp(char *fp, uint32_t expected_na,
                                   Oop *out_args, uint32_t *out_tags, uint32_t *out_na)
{
    uint32_t fna = (uint32_t)frameNumArgs(fp);
    if (expected_na != 0xFFFFFFFFU && fna != expected_na) return 0;
    if (1U + fna > LLVMIR_MM_MAX_ARITY) return 0;
    Oop rcvr = *(const Oop *)(fp + FoxIFReceiver);
    out_tags[0] = llvmir_mm_unforward_and_tag(&rcvr);
    out_args[0] = rcvr;
    for (uint32_t k = 0U; k < fna; k++) {
        Oop a = *(const Oop *)(fp + 8 + (intptr_t)(fna - k) * 8);
        out_tags[1U + k] = llvmir_mm_unforward_and_tag(&a);
        out_args[1U + k] = a;
    }
    if (out_na) *out_na = fna;
    return 1;
}

static int
llvmir_mm_read_args_from_home_context(Oop home_ctx, Oop expected_home_m, uint32_t expected_na,
                                      Oop *out_args, uint32_t *out_tags, uint32_t *out_na)
{
    uint32_t cci = 0U, cfmt = 0U;
    uint64_t cns = 0ULL;
    if (!llvmir_mm_ptr_info(&home_ctx, &cci, &cfmt, &cns)
        || cci != SPUR_CLASS_CONTEXT_IDX
        || cns < (uint64_t)CtxtTempFrameStart) {
        return 0;
    }
    Oop ctx_m = llvmir_mm_follow_fwd(
        *(const Oop *)((const char *)(uintptr_t)home_ctx + 8U + (size_t)MethodIndex * 8U));
    if (expected_home_m != 0 && ctx_m != expected_home_m) {
        return 0;
    }
    uint64_t m_hd = 0ULL;
    if (!llvmir_mm_is_valid_method(&ctx_m, expected_na, &m_hd)) {
        return 0;
    }
    uint32_t m_na = (uint32_t)((m_hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL);
    if (1U + m_na > LLVMIR_MM_MAX_ARITY) return 0;

    if (isMarriedOrWidowedContext((sqInt)home_ctx)) {
        if (isWidowedContext((sqInt)home_ctx)) {
            return 0;
        }
        char *mfp = frameOfMarriedContext((sqInt)home_ctx);
        if (!mfp || frameIsBlockActivation(mfp)) {
            return 0;
        }
        return llvmir_mm_read_args_from_method_fp(mfp, m_na, out_args, out_tags, out_na);
    }

    /* Single (divorced) Context on the heap: ensure it has not already returned (IP != nil) */
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop ip_oop = llvmir_mm_follow_fwd(
        *(const Oop *)((const char *)(uintptr_t)home_ctx + 8U + (size_t)InstructionPointerIndex * 8U));
    if (ip_oop == (Oop)GIV(nilObj)) {
        return 0;
    }
    if (cns < (uint64_t)CtxtTempFrameStart + (uint64_t)m_na) {
        return 0;
    }
    Oop rcvr = *(const Oop *)((const char *)(uintptr_t)home_ctx + 8U + (size_t)ReceiverIndex * 8U);
    out_tags[0] = llvmir_mm_unforward_and_tag(&rcvr);
    out_args[0] = rcvr;
    for (uint32_t k = 0U; k < m_na; k++) {
        Oop a = *(const Oop *)((const char *)(uintptr_t)home_ctx + 8U + (size_t)(CtxtTempFrameStart + k) * 8U);
        out_tags[1U + k] = llvmir_mm_unforward_and_tag(&a);
        out_args[1U + k] = a;
    }
    if (out_na) *out_na = m_na;
    return 1;
}

static int
llvmir_mm_read_args_from_block_fp(char *blk_fp, Oop home_m, uint32_t expected_na,
                                  Oop *out_args, uint32_t *out_tags, uint32_t *out_na)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    uint32_t bna = (uint32_t)frameNumArgs(blk_fp);
    Oop closure = llvmir_mm_follow_fwd(
        *(const Oop *)(blk_fp + FoxCallerSavedIP + 8 + (size_t)bna * 8U));
    uint32_t cl_ci = 0U, cl_fmt = 0U;
    uint64_t cl_ns = 0ULL;
    if (llvmir_mm_ptr_info(&closure, &cl_ci, &cl_fmt, &cl_ns)
        && cl_fmt <= 5U && cl_ns >= 4ULL) {
        Oop outer_ctx = llvmir_mm_follow_fwd(
            *(const Oop *)((const char *)(uintptr_t)closure + 8U + (size_t)FullClosureOuterContextIndex * 8U));
        for (int depth = 0; depth < 16 && outer_ctx != 0 && outer_ctx != nil_oop; depth++) {
            uint32_t cci = 0U, cfmt = 0U;
            uint64_t cns = 0ULL;
            if (!llvmir_mm_ptr_info(&outer_ctx, &cci, &cfmt, &cns)
                || cci != SPUR_CLASS_CONTEXT_IDX
                || cns < (uint64_t)CtxtTempFrameStart) {
                break;
            }
            Oop ctx_clos = llvmir_mm_follow_fwd(
                *(const Oop *)((const char *)(uintptr_t)outer_ctx + 8U + (size_t)ClosureIndex * 8U));
            if (ctx_clos == nil_oop) {
                return llvmir_mm_read_args_from_home_context(
                    outer_ctx, home_m, expected_na, out_args, out_tags, out_na);
            }
            uint32_t nci = 0U, nfmt = 0U;
            uint64_t nns = 0ULL;
            if (!llvmir_mm_ptr_info(&ctx_clos, &nci, &nfmt, &nns) || nfmt > 5U || nns < 1ULL) {
                break;
            }
            outer_ctx = llvmir_mm_follow_fwd(
                *(const Oop *)((const char *)(uintptr_t)ctx_clos + 8U + (size_t)FullClosureOuterContextIndex * 8U));
        }
    }

    /* Fallback for CleanBlockClosure (outerContext == nil): scan stack/sender chain
     * matching ONLY a non-block method activation of the exact lexical `home_m`! */
    char *f = *(char **)(blk_fp + FoxSavedFP);
    char *prev = blk_fp;
    for (int hop = 0; hop < 256; hop++) {
        if (f != NULL) {
            if (!frameIsBlockActivation(f)
                && llvmir_mm_follow_fwd(*(const Oop *)(f + FoxMethod)) == home_m) {
                return llvmir_mm_read_args_from_method_fp(f, expected_na, out_args, out_tags, out_na);
            }
            prev = f;
            f = *(char **)(f + FoxSavedFP);
        } else if (prev != NULL && (*(const uint8_t *)(prev + FoxIFrameFlags + 2)) != 0U) {
            /* Cross StackPage boundary via base frame's married Context SenderIndex */
            Oop base_ctx = llvmir_mm_follow_fwd(*(const Oop *)(prev + FoxThisContext));
            prev = NULL;
            uint32_t bci = 0U, bfmt = 0U;
            uint64_t bns = 0ULL;
            if (!llvmir_mm_ptr_info(&base_ctx, &bci, &bfmt, &bns)
                || bci != SPUR_CLASS_CONTEXT_IDX || bns < (uint64_t)CtxtTempFrameStart) {
                break;
            }
            Oop s_ctx = llvmir_mm_follow_fwd(
                *(const Oop *)((const char *)(uintptr_t)base_ctx + 8U + (size_t)SenderIndex * 8U));
            for (int chop = 0; chop < 256 && s_ctx != 0 && s_ctx != nil_oop && OOP_IS_PTR(s_ctx); chop++) {
                uint32_t sci = 0U, sfmt = 0U;
                uint64_t sns = 0ULL;
                if (!llvmir_mm_ptr_info(&s_ctx, &sci, &sfmt, &sns)
                    || sci != SPUR_CLASS_CONTEXT_IDX || sns < (uint64_t)CtxtTempFrameStart) {
                    break;
                }
                Oop s_clos = llvmir_mm_follow_fwd(
                    *(const Oop *)((const char *)(uintptr_t)s_ctx + 8U + (size_t)ClosureIndex * 8U));
                Oop s_m = llvmir_mm_follow_fwd(
                    *(const Oop *)((const char *)(uintptr_t)s_ctx + 8U + (size_t)MethodIndex * 8U));
                if (s_clos == nil_oop && s_m == home_m) {
                    return llvmir_mm_read_args_from_home_context(
                        s_ctx, home_m, expected_na, out_args, out_tags, out_na);
                }
                if (isMarriedOrWidowedContext((sqInt)s_ctx) && !isWidowedContext((sqInt)s_ctx)) {
                    f = frameOfMarriedContext((sqInt)s_ctx);
                    break;
                }
                s_ctx = llvmir_mm_follow_fwd(
                    *(const Oop *)((const char *)(uintptr_t)s_ctx + 8U + (size_t)SenderIndex * 8U));
            }
            if (f == NULL) break;
        } else {
            break;
        }
    }
    return 0;
}

/* Locate active `home_m` arguments for 3-arg primitiveCallNextMethod when argsArrayOrNil == nil */
static int
llvmir_mm_extract_explicit_home_args(char *cur_fp, Oop home_m, uint32_t expected_na,
                                     Oop *out_args, uint32_t *out_tags)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    char *f = cur_fp;
    char *prev = NULL;
    for (int hop = 0; hop < 256; hop++) {
        if (f != NULL) {
            Oop fm = llvmir_mm_follow_fwd(*(const Oop *)(f + FoxMethod));
            if (!frameIsBlockActivation(f)) {
                if (fm == home_m) {
                    return llvmir_mm_read_args_from_method_fp(f, expected_na, out_args, out_tags, NULL);
                }
            } else if (llvmir_mm_lexical_home_of_code(fm) == home_m) {
                return llvmir_mm_read_args_from_block_fp(f, home_m, expected_na, out_args, out_tags, NULL);
            }
            prev = f;
            f = *(char **)(f + FoxSavedFP);
        } else if (prev != NULL && (*(const uint8_t *)(prev + FoxIFrameFlags + 2)) != 0U) {
            Oop base_ctx = llvmir_mm_follow_fwd(*(const Oop *)(prev + FoxThisContext));
            prev = NULL;
            uint32_t bci = 0U, bfmt = 0U;
            uint64_t bns = 0ULL;
            if (!llvmir_mm_ptr_info(&base_ctx, &bci, &bfmt, &bns)
                || bci != SPUR_CLASS_CONTEXT_IDX || bns < (uint64_t)CtxtTempFrameStart) {
                break;
            }
            Oop s_ctx = llvmir_mm_follow_fwd(
                *(const Oop *)((const char *)(uintptr_t)base_ctx + 8U + (size_t)SenderIndex * 8U));
            for (int chop = 0; chop < 256 && s_ctx != 0 && s_ctx != nil_oop && OOP_IS_PTR(s_ctx); chop++) {
                uint32_t sci = 0U, sfmt = 0U;
                uint64_t sns = 0ULL;
                if (!llvmir_mm_ptr_info(&s_ctx, &sci, &sfmt, &sns)
                    || sci != SPUR_CLASS_CONTEXT_IDX || sns < (uint64_t)CtxtTempFrameStart) {
                    break;
                }
                Oop s_clos = llvmir_mm_follow_fwd(
                    *(const Oop *)((const char *)(uintptr_t)s_ctx + 8U + (size_t)ClosureIndex * 8U));
                Oop s_m = llvmir_mm_follow_fwd(
                    *(const Oop *)((const char *)(uintptr_t)s_ctx + 8U + (size_t)MethodIndex * 8U));
                if (s_clos == nil_oop && s_m == home_m) {
                    return llvmir_mm_read_args_from_home_context(
                        s_ctx, home_m, expected_na, out_args, out_tags, NULL);
                }
                if (isMarriedOrWidowedContext((sqInt)s_ctx) && !isWidowedContext((sqInt)s_ctx)) {
                    f = frameOfMarriedContext((sqInt)s_ctx);
                    break;
                }
                s_ctx = llvmir_mm_follow_fwd(
                    *(const Oop *)((const char *)(uintptr_t)s_ctx + 8U + (size_t)SenderIndex * 8U));
            }
            if (f == NULL) break;
        } else {
            break;
        }
    }
    return 0;
}

/* Check if `cand_stub` is a generic stub owning `home_m` as a rule targetMethod (returns 1)
 * or as fallbackMethod (returns -1 -> caller signals NO_NEXT 104); returns 0 if `cand_stub`
 * does not reference `home_m`, or -2 if the owning stub's descriptor/rules are malformed. */
static int
llvmir_mm_stub_contains_home_method(Oop cand_stub, Oop home_m, uint32_t home_na, LLVMIRMMStubDesc *out_desc)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    if (!llvmir_mm_peek_is_generic_stub(cand_stub)) {
        return 0;
    }
    cand_stub = llvmir_mm_follow_fwd(cand_stub);
    Oop raw_desc = *(const Oop *)((const char *)(uintptr_t)cand_stub + 24U);
    uint32_t dci = 0U, dfmt = 0U;
    uint64_t dns = 0ULL;
    if (!llvmir_mm_ptr_info(&raw_desc, &dci, &dfmt, &dns) || dfmt != 2U || dns != LLVMIR_MM_DESC_SLOTS) {
        return 0;
    }
    const Oop *dslots = (const Oop *)((const char *)(uintptr_t)raw_desc + 8U);
    Oop rarr = dslots[4];
    uint32_t rci = 0U, rfmt = 0U;
    uint64_t rns = 0ULL;
    int mentions_in_rules = 0;
    if (llvmir_mm_ptr_info(&rarr, &rci, &rfmt, &rns) && rfmt == 2U && rns <= 65535ULL) {
        const Oop *roops = (const Oop *)((const char *)(uintptr_t)rarr + 8U);
        for (uint64_t i = 0ULL; i < rns; i++) {
            Oop ro = roops[i];
            uint32_t ro_ci = 0U, ro_fmt = 0U;
            uint64_t ro_ns = 0ULL;
            if (llvmir_mm_ptr_info(&ro, &ro_ci, &ro_fmt, &ro_ns)
                && ro_fmt == 2U && ro_ns == LLVMIR_MM_RULE_SLOTS) {
                Oop tm = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)ro + 8U + 5U * 8U));
                if (tm == home_m) {
                    mentions_in_rules = 1;
                    break;
                }
            }
        }
    }
    if (!mentions_in_rules) {
        Oop fb = llvmir_mm_follow_fwd(dslots[9]);
        return (fb != nil_oop && fb == home_m) ? -1 : 0;
    }

    LLVMIRMMStubDesc d;
    if (!llvmir_mm_parse_stub_desc(cand_stub, home_na, &d)) {
        return -2;
    }
    for (uint32_t r = 0U; r < d.num_rules; r++) {
        LLVMIRMMRuleView rv;
        if (!llvmir_mm_parse_rule(&d, r, &rv)) {
            return -2;
        }
    }
    *out_desc = d;
    return 1;
}

/* Discover the owning generic stub for `home_m` along `rcvr_tag`'s superclass chain (0/1-arg form). */
static int
llvmir_mm_discover_stub_for_home(uint32_t rcvr_tag, Oop home_m, uint32_t home_na, LLVMIRMMStubDesc *out_desc)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop = (Oop)GIV(nilObj);
    if (rcvr_tag == 0U) return 0;

    Oop home_sel = (Oop)maybeSelectorOfMethod((sqInt)home_m);
    home_sel = llvmir_mm_follow_fwd(home_sel);

    Oop cls = (Oop)classOrNilAtIndex((sqInt)rcvr_tag);
    for (int depth = 0; depth < 64 && cls != 0 && cls != nil_oop && OOP_IS_PTR(cls); depth++) {
        uint32_t cci = 0U, cfmt = 0U;
        uint64_t cns = 0ULL;
        if (!llvmir_mm_ptr_info(&cls, &cci, &cfmt, &cns) || cfmt > 5U || cns <= (uint64_t)MethodDictionaryIndex) {
            break;
        }
        Oop md = *(const Oop *)((const char *)(uintptr_t)cls + 8U + MethodDictionaryIndex * 8U);
        uint32_t mdci = 0U, mdfmt = 0U;
        uint64_t mdns = 0ULL;
        if (llvmir_mm_ptr_info(&md, &mdci, &mdfmt, &mdns) && mdfmt <= 5U && mdns > (uint64_t)SelectorStart) {
            uint64_t cap = mdns - (uint64_t)SelectorStart;
            Oop marr = *(const Oop *)((const char *)(uintptr_t)md + 8U + MethodArrayIndex * 8U);
            uint32_t maci = 0U, mafmt = 0U;
            uint64_t mans = 0ULL;
            if (llvmir_mm_ptr_info(&marr, &maci, &mafmt, &mans) && mafmt == 2U && mans >= cap) {
                /* Pass A: fast selector match when home_m shares the generic selector */
                if (home_sel != 0 && home_sel != nil_oop) {
                    for (uint64_t idx = 0ULL; idx < cap; idx++) {
                        Oop k = llvmir_mm_follow_fwd(
                            *(const Oop *)((const char *)(uintptr_t)md + 8U + ((uint64_t)SelectorStart + idx) * 8U));
                        if (k == home_sel) {
                            Oop cand = *(const Oop *)((const char *)(uintptr_t)marr + 8U + idx * 8U);
                            int rc = llvmir_mm_stub_contains_home_method(cand, home_m, home_na, out_desc);
                            if (rc != 0) return rc;
                            break;
                        }
                    }
                }
                /* Pass B: scan methodDict methods for pragma-registered multi-methods (<multiMethod:...>)
                 * whose home_m selector differs from the generic stub selector */
                for (uint64_t idx = 0ULL; idx < cap; idx++) {
                    Oop cand = *(const Oop *)((const char *)(uintptr_t)marr + 8U + idx * 8U);
                    if (cand != nil_oop) {
                        int rc = llvmir_mm_stub_contains_home_method(cand, home_m, home_na, out_desc);
                        if (rc != 0) return rc;
                    }
                }
            }
        }
        cls = *(const Oop *)((const char *)(uintptr_t)cls + 8U + SuperclassIndex * 8U);
    }
    return 0;
}

/* =========================================================================
 * Built-In Module 'GenericDispatchVM' Primitives (Native + WebAssembly)
 * ========================================================================= */

/* 1. primitiveMultiDispatch */
static void
llvmir_prim_multi_dispatch(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    uint32_t nargs = (uint32_t)GIV(argumentCount);
    char *cur_sp   = GIV(stackPointer);
    Oop stub_m     = (Oop)GIV(newMethod);

    LLVMIRMMStubDesc desc;
    if (!llvmir_mm_parse_stub_desc(stub_m, nargs, &desc)) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    Oop args[LLVMIR_MM_MAX_ARITY];
    uint32_t tags[4] = { 0U, 0U, 0U, 0U };
    uint32_t all_tags[LLVMIR_MM_MAX_ARITY];
    for (uint32_t p = 0U; p < desc.arity; p++) {
        Oop *slot_p = (Oop *)(cur_sp + (size_t)(nargs - p) * 8U);
        uint32_t t = llvmir_mm_unforward_and_tag(slot_p);
        args[p]     = *slot_p;
        all_tags[p] = t;
        if (p < 4U) tags[p] = t;
    }

#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
    LLVMIRGenericOrcFn orc_fn = llvmir_mm_orc_lookup(&desc);
    if (orc_fn != NULL) {
        LLVMIRHotState *hs = llvmir_mm_get_orc_hot_state();
        uint64_t orc_val = 0ULL;
        int32_t orc_rc = orc_fn((void *)hs, cur_sp, nargs, &orc_val, (uint64_t)desc.desc_oop);
        if (orc_rc == 1) {
            g_mm_stat_orc_direct_hits++;
            char *nsp = cur_sp + (size_t)nargs * 8U;
            *(Oop *)nsp = (Oop)orc_val;
            GIV(stackPointer) = nsp;
            return;
        }
        if (orc_rc == 2 && orc_val >= 1ULL && orc_val <= (uint64_t)desc.num_rules) {
            LLVMIRMMRuleView rv;
            if (!llvmir_mm_parse_rule(&desc, (uint32_t)(orc_val - 1ULL), &rv)
                || !llvmir_mm_receiver_compatible_with_method(args[0], rv.target_method)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
                return;
            }
            g_mm_stat_orc_index_hits++;
            llvmir_mm_activate_in_interp(rv.target_method);
            return;
        }
    }
#endif

    int is_pred   = ((desc.policy_flags & LLVMIR_MM_POLICY_PREDICATES) != 0U);
    int cacheable = (!is_pred && desc.arity <= 4U);
    if (cacheable) {
        const LLVMIRMMCacheEntry *hit = llvmir_mm_cache_lookup(
            desc.stub_method, desc.epoch, tags[0], tags[1], tags[2], tags[3]);
        if (hit) {
            g_mm_stat_cache_hits++;
            llvmir_mm_activate_in_interp(hit->target_method);
            return;
        }
        g_mm_stat_cache_misses++;
    }

    Oop target_m = 0;
    uint32_t rule_idx = 0U;
    int saw_pred = 0;
    int res = llvmir_mm_resolve(&desc, args, all_tags, &target_m, &rule_idx, &saw_pred);
    if (res == LLVMIR_MM_ERR_AMBIGUOUS) {
        g_mm_stat_ambiguous++;
        GIV(primFailCode) = LLVMIR_MM_ERR_AMBIGUOUS;
        return;
    }
    if (res == LLVMIR_MM_ERR_NO_APPLICABLE) {
        g_mm_stat_not_found++;
        GIV(primFailCode) = LLVMIR_MM_ERR_NO_APPLICABLE;
        return;
    }
    if (res != LLVMIR_MM_OK) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    if (cacheable && !saw_pred) {
        llvmir_mm_cache_insert(desc.stub_method, desc.epoch,
                               tags[0], tags[1], tags[2], tags[3],
                               target_m, rule_idx);
    }

    llvmir_mm_activate_in_interp(target_m);
}

/* 2. primitiveCallNextMethod (stateless lexical-home design: 3-arg explicit + 0/1-arg forms) */
static void
llvmir_prim_call_next_method(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    Oop nil_oop     = (Oop)GIV(nilObj);
    sqInt call_nargs = GIV(argumentCount);
    if (call_nargs != 0 && call_nargs != 1 && call_nargs != 3) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }

    char *cur_fp = GIV(framePointer);
    char *cur_sp = GIV(stackPointer);
    if (!cur_fp || !cur_sp) {
        GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
        return;
    }

    LLVMIRMMStubDesc desc;
    Oop home_m = 0;
    Oop match_args[LLVMIR_MM_MAX_ARITY];
    uint32_t match_tags[LLVMIR_MM_MAX_ARITY];
    Oop exec_args[LLVMIR_MM_MAX_ARITY];
    int has_override_args = 0;

    if (call_nargs == 3) {
        /* 3-arg primary form: (stubOrDesc, homeMethod, argsArrayOrNil) */
        Oop stub_or_desc = *(const Oop *)(cur_sp + 16U);
        home_m           = *(const Oop *)(cur_sp + 8U);
        Oop args_or_nil  = llvmir_mm_follow_fwd(*(const Oop *)cur_sp);

        if (!llvmir_mm_parse_stub_or_desc(stub_or_desc, &desc)) {
            GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
            return;
        }
        if (!llvmir_mm_is_valid_method(&home_m, 0xFFFFFFFFU, NULL)
            || llvmir_mm_peek_is_generic_stub(home_m)) {
            GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
            return;
        }

        int in_rules = 0;
        for (uint32_t r = 0U; r < desc.num_rules; r++) {
            LLVMIRMMRuleView rv;
            if (!llvmir_mm_parse_rule(&desc, r, &rv)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
                return;
            }
            if (rv.target_method == home_m) {
                in_rules = 1;
            }
        }
        if (!in_rules) {
            GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
            return;
        }

        int have_frame_args = llvmir_mm_extract_explicit_home_args(
            cur_fp, home_m, desc.nargs, match_args, match_tags);

        if (args_or_nil != nil_oop) {
            uint32_t aci = 0U, afmt = 0U;
            uint64_t ans = 0ULL;
            if (!llvmir_mm_ptr_info(&args_or_nil, &aci, &afmt, &ans)
                || afmt != 2U || ans != (uint64_t)desc.arity) {
                GIV(primFailCode) = PrimErrBadArgument;
                return;
            }
            has_override_args = 1;
            for (uint32_t p = 0U; p < desc.arity; p++) {
                Oop elem = *(const Oop *)((const char *)(uintptr_t)args_or_nil + 8U + (size_t)p * 8U);
                uint32_t etag = llvmir_mm_unforward_and_tag(&elem);
                exec_args[p] = elem;
                if (!have_frame_args) {
                    match_args[p] = elem;
                    match_tags[p] = etag;
                }
            }
            if (!have_frame_args && !llvmir_mm_receiver_compatible_with_method(exec_args[0], home_m)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
                return;
            }
        } else {
            if (!have_frame_args) {
                GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
                return;
            }
            for (uint32_t p = 0U; p < desc.arity; p++) {
                exec_args[p] = match_args[p];
            }
        }
    } else {
        /* 0-arg / 1-arg compatibility form: locate lexical homeMethod directly from cur_fp
         * (following CompiledBlock outerCode ONLY — NEVER walking dynamic callers to other methods!). */
        Oop frame_code = llvmir_mm_follow_fwd(*(const Oop *)(cur_fp + FoxMethod));
        uint32_t home_na = 0U;
        if (!frameIsBlockActivation(cur_fp)) {
            home_m = frame_code;
            if (!llvmir_mm_is_valid_method(&home_m, 0xFFFFFFFFU, NULL)
                || llvmir_mm_peek_is_generic_stub(home_m)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
                return;
            }
            if (!llvmir_mm_read_args_from_method_fp(cur_fp, 0xFFFFFFFFU, match_args, match_tags, &home_na)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
                return;
            }
        } else {
            home_m = llvmir_mm_lexical_home_of_code(frame_code);
            if (home_m == 0 || llvmir_mm_peek_is_generic_stub(home_m)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
                return;
            }
            if (!llvmir_mm_read_args_from_block_fp(cur_fp, home_m, 0xFFFFFFFFU, match_args, match_tags, &home_na)) {
                GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
                return;
            }
        }

        int drc = llvmir_mm_discover_stub_for_home(match_tags[0], home_m, home_na, &desc);
        if (drc == -2) {
            GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
            return;
        }
        if (drc <= 0) {
            GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
            return;
        }

        for (uint32_t p = 0U; p < desc.arity; p++) {
            exec_args[p] = match_args[p];
        }

        if (call_nargs == 1) {
            Oop arr_oop = llvmir_mm_follow_fwd(*(const Oop *)cur_sp);
            if (arr_oop != nil_oop) {
                uint32_t aci = 0U, afmt = 0U;
                uint64_t ans = 0ULL;
                if (!llvmir_mm_ptr_info(&arr_oop, &aci, &afmt, &ans)
                    || afmt != 2U || ans != (uint64_t)desc.arity) {
                    GIV(primFailCode) = PrimErrBadArgument;
                    return;
                }
                has_override_args = 1;
                for (uint32_t p = 0U; p < desc.arity; p++) {
                    Oop elem = *(const Oop *)((const char *)(uintptr_t)arr_oop + 8U + (size_t)p * 8U);
                    (void)llvmir_mm_unforward_and_tag(&elem);
                    exec_args[p] = elem;
                }
            }
        }
    }
    (void)has_override_args;

    Oop stack_meths[LLVMIR_MM_MAX_RULES_STACK];
    Oop *ord_meths = stack_meths;
    uint32_t cap   = LLVMIR_MM_MAX_RULES_STACK;
    if (desc.num_rules > cap) {
        ord_meths = (Oop *)malloc((size_t)desc.num_rules * sizeof(Oop));
        if (!ord_meths) {
            GIV(primFailCode) = PrimErrNoMemory;
            return;
        }
        cap = desc.num_rules;
    }

    uint32_t ord_cnt = 0U;
    int orc = llvmir_mm_order_matches(&desc, match_args, match_tags, home_m, NULL, ord_meths, cap, &ord_cnt);
    if (orc != LLVMIR_MM_OK) {
        if (ord_meths != stack_meths) free(ord_meths);
        if (orc == LLVMIR_MM_ERR_AMBIGUOUS) g_mm_stat_ambiguous++;
        GIV(primFailCode) = orc;
        return;
    }

    Oop next_method = 0;
    int found_cur   = 0;
    for (uint32_t i = 0U; i < ord_cnt; i++) {
        if (ord_meths[i] == home_m) {
            found_cur = 1;
            if (i + 1U < ord_cnt) {
                next_method = ord_meths[i + 1U];
            }
            break;
        }
    }
    if (ord_meths != stack_meths) free(ord_meths);

    if (!found_cur) {
        GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
        return;
    }
    if (next_method == 0) {
        if (desc.fallback_method != nil_oop && desc.fallback_method != home_m) {
            next_method = desc.fallback_method;
        } else {
            GIV(primFailCode) = LLVMIR_MM_ERR_NO_NEXT;
            return;
        }
    }

    /* H3: Validate runtime receiver `exec_args[0]` (including explicit replacement receivers!)
     * against `next_method`'s `methodClass` BEFORE modifying the Smalltalk stack! */
    if (!llvmir_mm_receiver_compatible_with_method(exec_args[0], next_method)) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    /* Replace the primitive call's receiver + call_nargs slots on the stack with
     * [exec_args[0] (rcvr), exec_args[1], ..., exec_args[desc.nargs]] anchored at `saved_sp`,
     * so returning from next_method (pure Smalltalk, quick prim, or C prim) lands at `saved_sp`! */
    char *saved_sp   = cur_sp + (size_t)call_nargs * 8U;
    char *sp_for_nxt = saved_sp - (size_t)desc.nargs * 8U;
    if (GIV(stackPage) != NULL && sp_for_nxt <= GIV(stackPage)->lastAddress + 64) {
        GIV(primFailCode) = PrimErrLimitExceeded;
        return;
    }

    for (uint32_t p = 0U; p < desc.arity; p++) {
        *(Oop *)(saved_sp - (size_t)p * 8U) = exec_args[p];
    }
    GIV(stackPointer)  = sp_for_nxt;
    GIV(argumentCount) = (sqInt)desc.nargs;

    llvmir_mm_activate_in_interp(next_method);

    if (GIV(framePointer) == cur_fp) {
        /* next_method was a leaf quick/C primitive: restore call_nargs so outer primitive check matches */
        GIV(argumentCount) = call_nargs;
    }
}

/* 3. primitiveGenericDispatchStats */
static void
llvmir_prim_generic_dispatch_stats(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 0) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    uint64_t stats[9];
    llvmir_mm_fill_stats(stats);

    sqInt arr = instantiateClassindexableSize(splObj(ClassArray), 9);
    if (!arr) {
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }
    for (int i = 0; i < 9; i++) {
        uint64_t v = stats[i];
        if (v <= 0x0FFFFFFFFFFFFFFFULL) {
            storePointerUncheckedofObjectwithValue(i, arr, SMI_FROM((int64_t)v));
        } else {
            pushRemappableOop(arr);
            sqInt big = positive64BitIntegerFor((usqLong)v);
            arr = popRemappableOop();
            if (!big) {
                GIV(primFailCode) = PrimErrNoMemory;
                return;
            }
            storePointerofObjectwithValue(i, arr, big);
        }
    }
    *(Oop *)GIV(stackPointer) = (Oop)arr;
}

/* 4. primitiveGenericFlushCache (L1: delegate to Slang-generated primitiveFlushCache() + preparer hooks) */
static void
llvmir_prim_generic_flush_cache(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 0) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    uint64_t flushes_before = g_mm_stat_cache_flushes;

    /* Runs Slang's full flushMethodCache (methodCache + atCache + all LLVMInterpPreparer hooks) */
    primitiveFlushCache();
    llvmir_mm_flush_cache_impl(g_mm_stat_cache_flushes == flushes_before ? 1 : 0);

    *(Oop *)GIV(stackPointer) = (Oop)GIV(trueObj);
}

/* 5. primitiveGenericResolve: (stubMethodOrDesc, argsArray) -> targetMethod | nil
 *    Fails with 102 on symmetric ambiguity (Smalltalk wrapper returns `#ambiguous` — zero heap scan, M7!)
 *    or 103 on invalid descriptor / incompatible receiver. */
static void
llvmir_prim_generic_resolve(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 2) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *cur_sp = GIV(stackPointer);
    Oop stub_m   = *(const Oop *)(cur_sp + 8U);
    Oop args_arr = *(const Oop *)cur_sp;

    LLVMIRMMStubDesc desc;
    if (!llvmir_mm_parse_stub_or_desc(stub_m, &desc)) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }
    uint32_t aci = 0U, afmt = 0U;
    uint64_t ans = 0ULL;
    if (!llvmir_mm_ptr_info(&args_arr, &aci, &afmt, &ans) || afmt != 2U || ans != (uint64_t)desc.arity) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    Oop args[LLVMIR_MM_MAX_ARITY];
    uint32_t tags[LLVMIR_MM_MAX_ARITY];
    for (uint32_t p = 0U; p < desc.arity; p++) {
        Oop elem = *(const Oop *)((const char *)(uintptr_t)args_arr + 8U + (size_t)p * 8U);
        tags[p] = llvmir_mm_unforward_and_tag(&elem);
        args[p] = elem;
    }

    Oop target_m = 0;
    uint32_t rule_idx = 0U;
    int res = llvmir_mm_resolve(&desc, args, tags, &target_m, &rule_idx, NULL);
    if (res == LLVMIR_MM_ERR_AMBIGUOUS) {
        GIV(primFailCode) = LLVMIR_MM_ERR_AMBIGUOUS;
        return;
    }
    if (res == LLVMIR_MM_ERR_INVALID_DESC) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    Oop ret_oop = (res == LLVMIR_MM_OK) ? target_m : (Oop)GIV(nilObj);
    char *nsp = GIV(stackPointer) + 16U;
    *(Oop *)nsp = ret_oop;
    GIV(stackPointer) = nsp;
}

/* 6. primitiveGenericResolveAll: (stubMethodOrDesc, argsArray) -> Array of targetMethods
 *    Fails with 102 if symmetric mode encounters incomparable ties (M2), or 103 on invalid descriptor. */
static void
llvmir_prim_generic_resolve_all(void)
{
    DECL_MAYBE_SQ_GLOBAL_STRUCT;
    if (GIV(argumentCount) != 2) {
        GIV(primFailCode) = PrimErrBadNumArgs;
        return;
    }
    char *cur_sp = GIV(stackPointer);
    Oop stub_m   = *(const Oop *)(cur_sp + 8U);
    Oop args_arr = *(const Oop *)cur_sp;

    LLVMIRMMStubDesc desc;
    if (!llvmir_mm_parse_stub_or_desc(stub_m, &desc)) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }
    uint32_t aci = 0U, afmt = 0U;
    uint64_t ans = 0ULL;
    if (!llvmir_mm_ptr_info(&args_arr, &aci, &afmt, &ans) || afmt != 2U || ans != (uint64_t)desc.arity) {
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    Oop args[LLVMIR_MM_MAX_ARITY];
    uint32_t tags[LLVMIR_MM_MAX_ARITY];
    for (uint32_t p = 0U; p < desc.arity; p++) {
        Oop elem = *(const Oop *)((const char *)(uintptr_t)args_arr + 8U + (size_t)p * 8U);
        tags[p] = llvmir_mm_unforward_and_tag(&elem);
        args[p] = elem;
    }

    uint32_t stack_ridx[LLVMIR_MM_MAX_RULES_STACK];
    Oop      stack_meths[LLVMIR_MM_MAX_RULES_STACK];
    uint32_t *ord_ridx  = stack_ridx;
    Oop      *ord_meths = stack_meths;
    uint32_t cap        = LLVMIR_MM_MAX_RULES_STACK;
    if (desc.num_rules > cap) {
        ord_ridx  = (uint32_t *)malloc((size_t)desc.num_rules * sizeof(uint32_t));
        ord_meths = (Oop *)malloc((size_t)desc.num_rules * sizeof(Oop));
        if (!ord_ridx || !ord_meths) {
            if (ord_ridx != stack_ridx)   free(ord_ridx);
            if (ord_meths != stack_meths) free(ord_meths);
            GIV(primFailCode) = PrimErrNoMemory;
            return;
        }
        cap = desc.num_rules;
    }

    uint32_t ord_cnt = 0U;
    int orc = llvmir_mm_order_matches(&desc, args, tags, 0, ord_ridx, ord_meths, cap, &ord_cnt);
    if (orc != LLVMIR_MM_OK) {
        if (ord_ridx != stack_ridx)   free(ord_ridx);
        if (ord_meths != stack_meths) free(ord_meths);
        GIV(primFailCode) = orc;
        return;
    }

    int use_fallback = (ord_cnt == 0U && desc.fallback_method != (Oop)GIV(nilObj));
    if (use_fallback) {
        if (!llvmir_mm_receiver_compatible_with_method(args[0], desc.fallback_method)) {
            if (ord_ridx != stack_ridx)   free(ord_ridx);
            if (ord_meths != stack_meths) free(ord_meths);
            GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
            return;
        }
    } else {
        for (uint32_t i = 0U; i < ord_cnt; i++) {
            if (!llvmir_mm_receiver_compatible_with_method(args[0], ord_meths[i])) {
                if (ord_ridx != stack_ridx)   free(ord_ridx);
                if (ord_meths != stack_meths) free(ord_meths);
                GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
                return;
            }
        }
    }
    if (ord_meths != stack_meths) free(ord_meths);

    uint32_t total_out = use_fallback ? 1U : ord_cnt;

    /* Note: instantiateClassindexableSize may trigger a Scavenge; stubMethodOrDesc stays live
     * on the Smalltalk stack at GIV(stackPointer)+8, so we re-parse desc post-allocation
     * via GC-invariant 1-based ord_ridx[] to fetch 100% post-GC targetMethod Oops! */
    sqInt res_arr = instantiateClassindexableSize(splObj(ClassArray), (sqInt)total_out);
    if (!res_arr) {
        if (ord_ridx != stack_ridx) free(ord_ridx);
        GIV(primFailCode) = PrimErrNoMemory;
        return;
    }

    Oop live_stub = *(const Oop *)(GIV(stackPointer) + 8U);
    LLVMIRMMStubDesc live_desc;
    if (!llvmir_mm_parse_stub_or_desc(live_stub, &live_desc)) {
        if (ord_ridx != stack_ridx) free(ord_ridx);
        GIV(primFailCode) = LLVMIR_MM_ERR_INVALID_DESC;
        return;
    }

    if (use_fallback) {
        storePointerofObjectwithValue(0, res_arr, (sqInt)live_desc.fallback_method);
    } else {
        for (uint32_t i = 0U; i < ord_cnt; i++) {
            uint32_t ridx1 = ord_ridx[i];
            Oop rule = *(const Oop *)((const char *)(uintptr_t)live_desc.rules_array + 8U + (size_t)(ridx1 - 1U) * 8U);
            rule = llvmir_mm_follow_fwd(rule);
            Oop tm = llvmir_mm_follow_fwd(*(const Oop *)((const char *)(uintptr_t)rule + 8U + 5U * 8U));
            storePointerofObjectwithValue((sqInt)i, res_arr, (sqInt)tm);
        }
    }

    if (ord_ridx != stack_ridx) free(ord_ridx);

    char *nsp = GIV(stackPointer) + 16U;
    *(Oop *)nsp = (Oop)res_arr;
    GIV(stackPointer) = nsp;
}

/* =========================================================================
 * ORC ABI v4 Hooks (Compact 1024-Entry Open-Addressed Table, Native AOT/ORC)
 * ========================================================================= */
#if !defined(__EMSCRIPTEN__) && defined(LLVM_IR_AOT)
static void
llvmir_mm_orc_compact_tombstones(void)
{
    LLVMIRMMOrcEntry saved[LLVMIR_MM_ORC_HTAB_SIZE];
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < LLVMIR_MM_ORC_HTAB_SIZE; i++) {
        if (g_mm_orc_dispatchers[i].state == LLVMIR_MM_ORC_STATE_ACTIVE) {
            saved[n++] = g_mm_orc_dispatchers[i];
        }
    }
    memset(g_mm_orc_dispatchers, 0, sizeof(g_mm_orc_dispatchers));
    g_mm_orc_active_cnt = 0U;
    g_mm_orc_used_cnt   = 0U;
    for (uint32_t k = 0U; k < n; k++) {
        uint32_t idx = llvmir_mm_orc_slot_hash(saved[k].dispatcher_id);
        for (uint32_t p = 0U; p < LLVMIR_MM_ORC_HTAB_SIZE; p++) {
            LLVMIRMMOrcEntry *dst = &g_mm_orc_dispatchers[(idx + p) & LLVMIR_MM_ORC_HTAB_MASK];
            if (dst->state == LLVMIR_MM_ORC_STATE_EMPTY) {
                *dst = saved[k];
                g_mm_orc_active_cnt++;
                g_mm_orc_used_cnt++;
                break;
            }
        }
    }
}

static int
llvmir_orc_register_generic_dispatcher(uint32_t dispatcher_id, uint64_t desc_epoch,
                                       LLVMIRGenericOrcFn fn, uint32_t unit_id)
{
    if (dispatcher_id == 0U || dispatcher_id > 65535U || fn == NULL) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    if (g_mm_orc_used_cnt >= (LLVMIR_MM_ORC_HTAB_SIZE * 3U) / 4U
        && g_mm_orc_used_cnt > g_mm_orc_active_cnt) {
        llvmir_mm_orc_compact_tombstones();
    }

    uint32_t idx = llvmir_mm_orc_slot_hash(dispatcher_id);
    LLVMIRMMOrcEntry *first_tomb = NULL;
    for (uint32_t probe = 0U; probe < LLVMIR_MM_ORC_HTAB_SIZE; probe++) {
        LLVMIRMMOrcEntry *e = &g_mm_orc_dispatchers[(idx + probe) & LLVMIR_MM_ORC_HTAB_MASK];
        if (e->state == LLVMIR_MM_ORC_STATE_ACTIVE && e->dispatcher_id == dispatcher_id) {
            e->fn         = fn;
            e->desc_epoch = desc_epoch;
            e->unit_id    = unit_id;
            e->sig_hash   = 0U;
            e->arity      = 0U;
            llvmir_aot_observe_eden();
            return 1;
        }
        if (e->state == LLVMIR_MM_ORC_STATE_TOMBSTONE) {
            if (!first_tomb) first_tomb = e;
        } else if (e->state == LLVMIR_MM_ORC_STATE_EMPTY) {
            LLVMIRMMOrcEntry *dst = first_tomb ? first_tomb : e;
            if (dst == e) {
                if (g_mm_orc_used_cnt + 1U >= LLVMIR_MM_ORC_HTAB_SIZE) {
                    return LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
                }
                g_mm_orc_used_cnt++;
            }
            dst->fn            = fn;
            dst->desc_epoch    = desc_epoch;
            dst->dispatcher_id = dispatcher_id;
            dst->unit_id       = unit_id;
            dst->sig_hash      = 0U;
            dst->arity         = 0U;
            dst->state         = LLVMIR_MM_ORC_STATE_ACTIVE;
            g_mm_orc_active_cnt++;
            llvmir_aot_observe_eden();
            return 1;
        }
    }
    return LLVMIR_ORC_ERR_SLOTS_EXHAUSTED;
}

static int
llvmir_orc_unregister_generic_dispatcher(uint32_t dispatcher_id)
{
    if (dispatcher_id == 0U || dispatcher_id > 65535U) {
        return LLVMIR_ORC_ERR_GENERIC;
    }
    if (g_mm_orc_active_cnt == 0U) {
        return 0;
    }
    uint32_t idx = llvmir_mm_orc_slot_hash(dispatcher_id);
    for (uint32_t probe = 0U; probe < LLVMIR_MM_ORC_HTAB_SIZE; probe++) {
        LLVMIRMMOrcEntry *e = &g_mm_orc_dispatchers[(idx + probe) & LLVMIR_MM_ORC_HTAB_MASK];
        if (e->state == LLVMIR_MM_ORC_STATE_EMPTY) {
            return 0;
        }
        if (e->state == LLVMIR_MM_ORC_STATE_ACTIVE && e->dispatcher_id == dispatcher_id) {
            memset(e, 0, sizeof(*e));
            e->state = LLVMIR_MM_ORC_STATE_TOMBSTONE;
            if (g_mm_orc_active_cnt > 0U) g_mm_orc_active_cnt--;
            if (g_mm_orc_active_cnt == 0U) {
                memset(g_mm_orc_dispatchers, 0, sizeof(g_mm_orc_dispatchers));
                g_mm_orc_used_cnt = 0U;
            }
            return 1;
        }
    }
    return 0;
}

static uint32_t
llvmir_orc_reclaim_unit_generic_dispatchers(uint32_t unit_id)
{
    if (unit_id == 0U || g_mm_orc_active_cnt == 0U) {
        return 0U;
    }
    uint32_t removed = 0U;
    for (uint32_t i = 0U; i < LLVMIR_MM_ORC_HTAB_SIZE; i++) {
        LLVMIRMMOrcEntry *e = &g_mm_orc_dispatchers[i];
        if (e->state == LLVMIR_MM_ORC_STATE_ACTIVE && e->unit_id == unit_id) {
            memset(e, 0, sizeof(*e));
            e->state = LLVMIR_MM_ORC_STATE_TOMBSTONE;
            if (g_mm_orc_active_cnt > 0U) g_mm_orc_active_cnt--;
            removed++;
        }
    }
    if (g_mm_orc_active_cnt == 0U) {
        memset(g_mm_orc_dispatchers, 0, sizeof(g_mm_orc_dispatchers));
        g_mm_orc_used_cnt = 0U;
    }
    return removed;
}

static void
llvmir_orc_generic_dispatch_stats(uint64_t out_stats[9])
{
    if (!out_stats) return;
    llvmir_mm_fill_stats(out_stats);
}
#endif /* !__EMSCRIPTEN__ && LLVM_IR_AOT */

#endif /* PHARO_LLVMIR_GENERIC_DISPATCH_INC */
