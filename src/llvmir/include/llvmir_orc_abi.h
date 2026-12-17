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

#define LLVMIR_ORC_ABI_VERSION 1U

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
} LLVMIRVMOrcInterface;

extern const LLVMIRVMOrcInterface *llvmir_orc_vm_interface(uint32_t abi_version);

#ifdef __cplusplus
}
#endif

#endif /* PHARO_LLVMIR_ORC_ABI_H */
