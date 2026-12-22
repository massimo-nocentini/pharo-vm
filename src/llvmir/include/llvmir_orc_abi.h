/* llvmir_orc_abi.h - Versioned C ABI between Pharo VM (runtime_bridge.inc)
 *                    and the optional LLVMOrcPlugin dynamic ORC JIT plugin.
 *
 * Shared between C11 VM code and C++17 LLVMOrcPlugin code.
 */
#ifndef PHARO_LLVMIR_ORC_ABI_H
#define PHARO_LLVMIR_ORC_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LLVMIR_ORC_ABI_VERSION_V1 1U
#define LLVMIR_ORC_ABI_VERSION_V2 2U
#define LLVMIR_ORC_ABI_VERSION_V3 3U
#define LLVMIR_ORC_ABI_VERSION_V4 4U
#define LLVMIR_ORC_ABI_VERSION    4U

/* Bit flags on LLVMIRAotEntry.flags (bits 0..3 reserved for OSR/M6/M4/M5/pin) */
#define LLVMIR_AOT_FLAG_SPECULATIVE (1U << 4)
#define LLVMIR_AOT_FLAG_LIT_KEYED   (1U << 5)

enum {
    LLVMIR_PIC_STATE_EMPTY      = 0U,
    LLVMIR_PIC_STATE_MONO_PURE  = 1U,
    LLVMIR_PIC_STATE_MONO_QUICK = 2U,
    LLVMIR_PIC_STATE_MONO_CPRIM = 3U,
    LLVMIR_PIC_STATE_POLY       = 4U
};

/* Bit flags on LLVMIRPicSiteProfileV4.pic_flags.
 * Note: For non-generic sends (LLVMIR_PIC_FLAG_GENERIC == 0), ARG0_MONO / ARG1_MONO
 * are hint bits sampled on PIC misses (always emit runtime class guards when speculating).
 * For generic sends (LLVMIR_PIC_FLAG_GENERIC != 0), single-receiver PIC ways are never
 * installed and sites with nargs > 2 are forced to LLVMIR_PIC_STATE_POLY. */
#define LLVMIR_PIC_FLAG_OVERFLOWED (1U << 0)
#define LLVMIR_PIC_FLAG_IS_SUPER   (1U << 1)
#define LLVMIR_PIC_FLAG_GENERIC    (1U << 2)
#define LLVMIR_PIC_FLAG_ARG0_MONO  (1U << 3)
#define LLVMIR_PIC_FLAG_ARG1_MONO  (1U << 4)
#define LLVMIR_PIC_FLAG_PREDICATED (1U << 5)

enum {
    LLVMIR_AOT_SLOT_EMPTY   = 0U,
    LLVMIR_AOT_SLOT_STATIC  = 1U,
    LLVMIR_AOT_SLOT_LIVE    = 2U,
    LLVMIR_AOT_SLOT_RETIRED = 3U
};

enum {
    LLVMIR_ORC_OPT_FORCE_BAIL_EVERY_PC = 1U
};

enum {
    LLVMIR_ORC_ERR_GENERIC         = -1,
    LLVMIR_ORC_ERR_STATIC_SLOT     = -2,
    LLVMIR_ORC_ERR_SLOTS_EXHAUSTED = -3,
    LLVMIR_ORC_ERR_OOM             = -4
};

typedef struct LLVMIRNamedSymbol {
    const char *name;
    void       *addr;
} LLVMIRNamedSymbol;

typedef struct LLVMIRVMLayoutInfo {
    uint32_t abi_version;
    uint32_t ptr_size;
    uint32_t has_jit;
    uint32_t has_aot;
    uint64_t layout_hash;
    uint32_t hot_state_size;
    uint32_t aot_entry_size;
    uint32_t aot_slot_size;
    uint32_t off_stackLimitPtr;
    uint32_t off_nilObj;
    uint32_t off_falseObj;
    uint32_t off_trueObj;
    uint32_t off_methodCache;
    uint32_t off_classTableFirstPage;
    uint32_t off_out_ip;
    uint32_t off_out_sp;
    uint32_t off_out_fp;
    uint32_t off_out_method;
    uint32_t off_out_tos;
    uint32_t off_aotOutEntry;
    uint32_t off_aotEpochPtr;
    uint32_t off_aotOutPc;
    uint32_t off_aotArrayClassIdx;
    uint32_t off_aotByteArrayClassIdx;
    uint32_t off_aotByteStringClassIdx;
    uint32_t off_aotFloat32ArrayClassIdx;
    uint32_t off_aotFloat64ArrayClassIdx;
    uint32_t off_aotWordArrayClassIdx;
    uint32_t off_aotFastFlagsPtr;
    uint32_t off_aotSelFlagsPtr;
    uint32_t off_aotInt32ArrayClassIdx;
    uint32_t aot_bailout_sentinel;
    uint32_t aot_max_depth;
} LLVMIRVMLayoutInfo;

typedef struct LLVMIRAotMethodKey {
    uint64_t       header_oop;
    uint64_t       hash;
    uint32_t       bc_len;
    const uint8_t *bc_bytes;
    uint64_t       lit_hash;
} LLVMIRAotMethodKey;

typedef struct LLVMIRAotSlotStats {
    uint32_t state;
    uint32_t unit_id;
    uint32_t flags;
    uint32_t bc_len;
    uint64_t hits;
    uint64_t hash;
    uint64_t header_oop;
} LLVMIRAotSlotStats;

typedef struct LLVMIRAotRegistryStats {
    uint32_t static_count;
    uint32_t live_count;
    uint32_t retired_count;
    uint32_t total_slots;
    uint32_t htab_size;
    uint32_t max_bclen;
    uint64_t aot_epoch;
    uint64_t total_matches;
} LLVMIRAotRegistryStats;

typedef struct LLVMIRHotMethodRecord {
    uint64_t header_oop;
    uint64_t hash;
    uint32_t bc_len;
    uint32_t osr_count;
    uint64_t hot_score;
    uint16_t num_pic_sites;
    uint16_t mono_pic_sites;
    uint16_t poly_pic_sites;
    uint16_t pad;
    uint64_t lit_hash;
} LLVMIRHotMethodRecord;

typedef struct LLVMIRPicSiteProfile {
    uint16_t bc_off;          /* 0-based byte offset into method bytecodes (0 .. bc_len-1) */
    uint8_t  nargs;
    uint8_t  state;           /* LLVMIR_PIC_STATE_* */
    uint32_t rcvr_class_idx;  /* 0 if empty or poly */
    uint64_t callee_header_oop;
    uint64_t callee_hash;
    uint32_t callee_bc_len;
    uint32_t callee_prim_idx; /* 0 for pure Smalltalk or empty/poly */
    uint64_t callee_lit_hash;
} LLVMIRPicSiteProfile;

typedef struct LLVMIRPicSiteProfileV4 {
    /* Exact V2/V3 prefix (matches LLVMIRPicSiteProfile byte-for-byte) */
    uint16_t bc_off;
    uint8_t  nargs;
    uint8_t  state;
    uint32_t rcvr_class_idx;
    uint64_t callee_header_oop;
    uint64_t callee_hash;
    uint32_t callee_bc_len;
    uint32_t callee_prim_idx;
    uint64_t callee_lit_hash;
    /* V4 multi-arg & generic dispatch extensions */
    uint32_t arg0_class_idx;  /* 0 if unused, empty, or polymorphic */
    uint32_t arg1_class_idx;  /* 0 if unused, empty, or polymorphic */
    uint32_t pic_flags;       /* LLVMIR_PIC_FLAG_* */
    uint32_t pad;
} LLVMIRPicSiteProfileV4;

/* Live Tier-3 ORC decision-tree entry point for VM-native multiple dispatch.
 * Return codes:
 *   0 = miss / epoch mismatch -> fall back to VM C cache & specificity resolver
 *   1 = direct native Oop result stored in *out_val (zero frame push!)
 *   2 = 1-based ruleIndex stored in *out_val -> activate rulesArray[idx-1].targetMethod
 * desc_oop is the live GC-current Spur64 Oop of stub literal 1 (11-slot descriptor Array). */
typedef int32_t (*LLVMIRGenericOrcFn)(void *hot_state, char *sp, uint32_t nargs,
                                      uint64_t *out_val, uint64_t desc_oop);

enum {
    LLVMIR_PRIM_OVERRIDE_NUMBERED = 1U,
    LLVMIR_PRIM_OVERRIDE_NAMED    = 2U
};

typedef struct LLVMIRPrimitiveOverrideInfo {
    uint32_t kind;       /* LLVMIR_PRIM_OVERRIDE_NUMBERED or LLVMIR_PRIM_OVERRIDE_NAMED */
    int32_t  prim_idx;   /* > 0 for numbered, -1 for named */
    uint32_t unit_id;    /* ORC unit id owning the override */
    uint32_t pad;
    void    *override_fn;
    void    *orig_fn;
    char     module_name[64];
    char     prim_name[96];
} LLVMIRPrimitiveOverrideInfo;

typedef struct LLVMIRVMOrcInterface {
    uint32_t                 abi_version;
    uint32_t                 num_symbols;
    const LLVMIRNamedSymbol *symbols;
    void    (*get_layout)(LLVMIRVMLayoutInfo *out);
    int     (*compute_method_key)(uintptr_t method_oop, LLVMIRAotMethodKey *out);
    int32_t (*register_entry)(uintptr_t method_oop, uint32_t flags, void *aot_fn, void *jit_e0, uint32_t unit_id, int32_t *out_displaced_slot);
    int     (*retire_slot)(int32_t slot);
    int32_t (*retire_unit)(uint32_t unit_id);
    int32_t (*slot_for_method)(uintptr_t method_oop);
    int     (*slot_stats)(int32_t slot, LLVMIRAotSlotStats *out);
    void    (*registry_stats)(LLVMIRAotRegistryStats *out);
    int     (*set_option)(uint32_t key, int64_t val);
    uint64_t (*get_aot_epoch)(void);
    uint32_t (*reclaim_unit_slots)(uint32_t unit_id);
    /* ABI v2 additions (always appended at end to preserve v1 field offsets) */
    uint32_t (*get_hot_methods)(LLVMIRHotMethodRecord *out, uint32_t max_count, uint32_t min_score);
    uint32_t (*get_pic_profile)(uintptr_t method_oop, LLVMIRPicSiteProfile *out, uint32_t max_sites, uint64_t *out_epoch);
    void     (*reset_telemetry)(void);
    /* ABI v3 additions: live primitive override hooks (always appended at end) */
    int      (*register_numbered_primitive)(int32_t prim_idx, void *fn, uint32_t unit_id, void **out_orig_fn);
    int      (*unregister_numbered_primitive)(int32_t prim_idx);
    int      (*register_named_primitive)(const char *module_name, const char *prim_name, void *fn, uint32_t unit_id, void **out_orig_fn);
    int      (*unregister_named_primitive)(const char *module_name, const char *prim_name);
    uint32_t (*reclaim_unit_primitives)(uint32_t unit_id);
    uint32_t (*list_primitive_overrides)(LLVMIRPrimitiveOverrideInfo *out, uint32_t max_count);
    void     (*unregister_all_primitives)(void);
    /* ABI v4 additions: multi-arg PIC telemetry & VM-native generic dispatch ORC hooks */
    uint32_t (*get_pic_profile_v4)(uintptr_t method_oop, LLVMIRPicSiteProfileV4 *out, uint32_t max_sites, uint64_t *out_epoch);
    int      (*register_generic_dispatcher)(uint32_t dispatcher_id, uint64_t desc_epoch, LLVMIRGenericOrcFn fn, uint32_t unit_id);
    int      (*unregister_generic_dispatcher)(uint32_t dispatcher_id);
    uint32_t (*reclaim_unit_generic_dispatchers)(uint32_t unit_id);
    void     (*generic_dispatch_stats)(uint64_t out_stats[9]);
} LLVMIRVMOrcInterface;

extern const LLVMIRVMOrcInterface *llvmir_orc_vm_interface(uint32_t abi_version);

#ifdef __cplusplus
}
#endif

#endif /* PHARO_LLVMIR_ORC_ABI_H */
