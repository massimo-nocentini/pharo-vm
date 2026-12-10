/* vm_types.h - Uniform Spur 64-bit object representation, SistaV1 opcodes,
 *              and shared frame layout across Interpreter, Copy-and-Patch JIT,
 *              and Offline AOT backends.
 */
#ifndef PHARO_LLVM_PROTO_VM_TYPES_H
#define PHARO_LLVM_PROTO_VM_TYPES_H

#include <stddef.h>
#include <stdint.h>

/* -------------------------------------------------------------------------
 * Spur 64-bit Oop tagging (identical to Pharo Spur64)
 *   - SmallInteger: low 3 bits == 1  -> value = oop >> 3, oop = (val << 3) | 1
 *   - Immediate/Special oops: aligned non-zero sentinels (< 0x1000)
 *   - Heap objects: 8-byte aligned pointer to VMObject (low 3 bits == 0)
 * ------------------------------------------------------------------------- */
typedef int64_t Oop;

#define OOP_TAG_MASK   ((int64_t)7)
#define OOP_SMI_TAG    ((int64_t)1)

#define OOP_NIL        ((Oop)8)
#define OOP_FALSE      ((Oop)16)
#define OOP_TRUE       ((Oop)24)

#define OOP_IS_SMI(o)  (((o) & OOP_TAG_MASK) == OOP_SMI_TAG)
#define OOP_IS_PTR(o)  (((o) & OOP_TAG_MASK) == 0 && (uint64_t)(o) >= 0x1000ULL)
#define SMI_FROM(v)    ((Oop)(((uint64_t)(int64_t)(v) << 3) | 1ULL))
#define SMI_TO_I64(o)  ((int64_t)(o) >> 3)

/* Class indices (Spur-style compact class indices) */
enum {
    CLASS_SMALL_INTEGER = 1,
    CLASS_NIL           = 2,
    CLASS_BOOLEAN       = 3,
    CLASS_ARRAY         = 4,
    CLASS_POINT         = 5,
    CLASS_BENCH_RCVR    = 6,
    CLASS_MAX           = 16
};

/* Heap object layout: 8-byte Spur-style header + Oop slots[] */
typedef struct VMObject {
    uint32_t class_index;
    uint32_t num_slots;
    Oop      slots[];
} VMObject;

static inline uint32_t oop_class_index(Oop o) {
    if (OOP_IS_SMI(o)) return CLASS_SMALL_INTEGER;
    if (o == OOP_NIL) return CLASS_NIL;
    if (o == OOP_FALSE || o == OOP_TRUE) return CLASS_BOOLEAN;
    return ((const VMObject *)(uintptr_t)o)->class_index;
}

/* -------------------------------------------------------------------------
 * Pharo SistaV1 Opcodes (exact opcode numbers from fastinterp/handlers.inc)
 * ------------------------------------------------------------------------- */
enum SistaV1Opcode {
    /* Push receiver ivars 0..7 */
    OP_PUSH_IVAR_0    = 0,
    OP_PUSH_IVAR_1    = 1,
    OP_PUSH_IVAR_2    = 2,
    OP_PUSH_IVAR_3    = 3,
    /* Push literal constants 0..7 */
    OP_PUSH_LIT_0     = 32,
    OP_PUSH_LIT_1     = 33,
    OP_PUSH_LIT_2     = 34,
    OP_PUSH_LIT_3     = 35,
    /* Push temps 0..7 */
    OP_PUSH_TEMP_0    = 64,
    OP_PUSH_TEMP_1    = 65,
    OP_PUSH_TEMP_2    = 66,
    OP_PUSH_TEMP_3    = 67,
    OP_PUSH_TEMP_4    = 68,
    OP_PUSH_TEMP_5    = 69,
    OP_PUSH_TEMP_6    = 70,
    OP_PUSH_TEMP_7    = 71,
    /* Special pushes */
    OP_PUSH_RCVR      = 76,
    OP_PUSH_TRUE      = 77,
    OP_PUSH_FALSE     = 78,
    OP_PUSH_NIL       = 79,
    OP_PUSH_ZERO      = 80,
    OP_PUSH_ONE       = 81,
    OP_DUP            = 83,
    /* Returns */
    OP_RETURN_RCVR    = 88,
    OP_RETURN_TRUE    = 89,
    OP_RETURN_FALSE   = 90,
    OP_RETURN_NIL     = 91,
    OP_RETURN_TOP     = 92,
    /* Special arithmetic & comparison selectors */
    OP_SEND_ADD       = 96,
    OP_SEND_SUB       = 97,
    OP_SEND_LT        = 98,
    OP_SEND_GT        = 99,
    OP_SEND_LE        = 100,
    OP_SEND_GE        = 101,
    OP_SEND_EQ        = 102,
    OP_SEND_NE        = 103,
    OP_SEND_MUL       = 104,
    /* Special Array selectors */
    OP_SEND_AT        = 112,
    OP_SEND_AT_PUT    = 113,
    OP_SEND_SIZE      = 114,
    /* Literal selector sends (0, 1, 2 args, literal index 0..3) */
    OP_SEND_0ARG_0    = 128,
    OP_SEND_0ARG_1    = 129,
    OP_SEND_1ARG_0    = 144,
    OP_SEND_1ARG_1    = 145,
    OP_SEND_2ARG_0    = 160,
    /* Pop-into ivars 0..3 */
    OP_POP_IVAR_0     = 200,
    OP_POP_IVAR_1     = 201,
    OP_POP_IVAR_2     = 202,
    OP_POP_IVAR_3     = 203,
    /* Pop-into temps 0..7 */
    OP_POP_TEMP_0     = 208,
    OP_POP_TEMP_1     = 209,
    OP_POP_TEMP_2     = 210,
    OP_POP_TEMP_3     = 211,
    OP_POP_TEMP_4     = 212,
    OP_POP_TEMP_5     = 213,
    OP_POP_TEMP_6     = 214,
    OP_POP_TEMP_7     = 215,
    OP_POP            = 216,
    /* Extended & 2-byte instructions */
    OP_EXT_B          = 225, /* followed by hi8, OP_JUMP_FWD_U8(237), lo8 -> signed 16-bit jump */
    OP_PUSH_LIT_U8    = 228,
    OP_PUSH_TEMP_U8   = 229,
    OP_PUSH_INT_U8    = 232,
    OP_JUMP_FWD_U8    = 237,
    OP_JUMP_TRUE_U8   = 238,
    OP_JUMP_FALSE_U8  = 239,
    OP_POP_TEMP_U8    = 242,
    OP_STORE_TEMP_U8  = 245,

    /* Internal fused superinstruction IDs (used by Copy-and-Patch & optimizer) */
    OP_FUSED_LT_JFALSE = 256,
    OP_FUSED_LE_JFALSE = 257,
    OP_FUSED_ADD_ONE   = 258
};

/* -------------------------------------------------------------------------
 * Forward declarations & Monomorphic Inline Cache (IC)
 * ------------------------------------------------------------------------- */
typedef struct CompiledMethod CompiledMethod;
typedef struct VMFrame        VMFrame;
typedef struct VMState        VMState;

/* Entry function pointer (unified calling convention across tiers:
 *   x86-64/AArch64: ghccc (vm, ip, sp, fp, tos, method) -> Oop
 *   wasm32/switch:  standard C/musttail signature
 */
typedef Oop (*VMEntryFn)(VMState *vm, const uint8_t *ip, Oop *sp,
                         VMFrame *fp, Oop tos, CompiledMethod *method);

typedef struct ICSlot {
    uint32_t        cached_class;  /* 0 = uninitialized */
    uint32_t        selector_id;
    CompiledMethod *cached_method;
    void           *cached_entry;  /* native/interp/aot entry for cached_method */
} ICSlot;

#define MAX_METHOD_LITERALS 32
#define MAX_METHOD_ICS      16
#define MAX_FRAME_TEMPS     16

struct CompiledMethod {
    const char    *name;                 /* 0: ptr */
    const uint8_t *bytecodes;            /* 1: ptr */
    void          *active_entry;         /* 2: ptr */
    void          *jit_code;             /* 3: ptr */
    void          *aot_code;             /* 4: ptr */
    uint64_t      *jit_data_pool;        /* 5: ptr (6 ptrs -> 8B aligned on 32 & 64-bit) */
    uint32_t       selector_id;          /* 6: i32 */
    uint32_t       owner_class;          /* 7: i32 */
    uint32_t       num_args;             /* 8: i32 */
    uint32_t       num_temps;            /* 9: i32 */
    uint32_t       bytecode_len;         /* 10: i32 */
    uint32_t       num_literals;         /* 11: i32 */
    uint32_t       num_ics;              /* 12: i32 */
    uint32_t       jit_data_pool_len;    /* 13: i32 (8 i32s -> 32B, 8B aligned) */
    Oop            literals[MAX_METHOD_LITERALS]; /* 14: [32 x i64] */
    ICSlot         ics[MAX_METHOD_ICS];           /* 15: [16 x %struct.ICSlot] */
    uint64_t       jit_code_size;                 /* 16: i64 */
    uint32_t       jit_lit_pool_map[MAX_METHOD_LITERALS]; /* 17: [32 x i32] */
};

/* -------------------------------------------------------------------------
 * Uniform Stack Frame Layout (shared identically by ALL execution tiers!)
 * Offset table (64-bit):
 *    0: caller_fp
 *    8: caller_ip
 *   16: caller_resume
 *   24: caller_method
 *   32: caller_sp
 *   40: method
 *   48: receiver
 *   56: num_args_temps
 *   64: temps[0..15]  (each 8 bytes -> offset = 64 + 8*i)
 * ------------------------------------------------------------------------- */
struct VMFrame {
    VMFrame        *caller_fp;
    const uint8_t  *caller_ip;
    void           *caller_resume;
    CompiledMethod *caller_method;
    Oop            *caller_sp;
    CompiledMethod *method;
    Oop             receiver;
    uint64_t        num_args_temps;
    Oop             temps[MAX_FRAME_TEMPS];
};

/* Method dictionary entry (simple flat table for prototype) */
#define MAX_METHODS 64
#define MAX_OBJECTS 256

struct VMState {
    Oop            *stack_base;          /* 0: ptr */
    Oop            *stack_top;           /* 1: ptr */
    VMFrame        *frame_base;          /* 2: ptr */
    VMFrame        *frame_limit;         /* 3: ptr */
    void           *interp_enter_s0;     /* 4: ptr */
    void           *interp_resume_s1;    /* 5: ptr (6 ptrs -> 8B aligned on 32 & 64-bit) */
    uint64_t        safepoint_countdown; /* 6: i64 */
    uint64_t        safepoint_hits;      /* 7: i64 */
    uint64_t        ic_misses;           /* 8: i64 */
    uint64_t        slow_path_calls;     /* 9: i64 */
    uint64_t        gc_count;            /* 10: i64 */
    uint32_t        num_methods;         /* 11: i32 */
    uint32_t        num_objects;         /* 12: i32 */
    uint32_t        last_walk_depth;     /* 13: i32 */
    uint32_t        _pad;                /* 14: i32 */
    CompiledMethod *methods[MAX_METHODS];
    VMObject       *objects[MAX_OBJECTS];
    const char     *last_walk_names[32];
    uint32_t        last_walk_pcs[32];
};

/* Runtime helper API (defined in vm_runtime.c) */
void            vm_init(VMState *vm);
void            vm_destroy(VMState *vm);
void            vm_register_method(VMState *vm, CompiledMethod *m);
void            vm_reset_ics(VMState *vm);
VMObject       *vm_alloc_array(VMState *vm, uint32_t num_slots, Oop fill);
VMObject       *vm_alloc_object(VMState *vm, uint32_t class_index, uint32_t num_slots);
CompiledMethod *vm_lookup(VMState *vm, uint32_t class_index, uint32_t selector_id);

/* Simulate a Spur moving GC relocating an object (updates literals + JIT data pools!) */
VMObject       *vm_gc_relocate_object(VMState *vm, VMObject *old_obj);

/* Uniform thisContext-style stack walker (works identically across interp/JIT/AOT!) */
uint32_t        vm_walk_frames(VMState *vm, VMFrame *fp, const uint8_t *ip);

/* Cold runtime helpers called by lowered LLVM IR handlers */
Oop  vm_slow_add(VMState *vm, Oop a, Oop b);
Oop  vm_slow_sub(VMState *vm, Oop a, Oop b);
Oop  vm_slow_mul(VMState *vm, Oop a, Oop b);
Oop  vm_slow_at(VMState *vm, Oop rcvr, Oop idx);
Oop  vm_slow_at_put(VMState *vm, Oop rcvr, Oop idx, Oop val);
void vm_safepoint_poll(VMState *vm, VMFrame *fp, const uint8_t *ip);
CompiledMethod *vm_ic_miss(VMState *vm, ICSlot *ic, uint32_t rcvr_class, uint32_t selector_id);

#endif /* PHARO_LLVM_PROTO_VM_TYPES_H */
