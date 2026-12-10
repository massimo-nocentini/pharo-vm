/* vm_runtime.c - Uniform runtime support shared by all execution tiers
 *                (Switch Interpreter, LLVM IR Threaded Interpreter,
 *                 Copy-and-Patch Baseline JIT, and Offline AOT).
 */
#include "vm_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VM_VALUE_STACK_SLOTS 65536
#define VM_FRAME_STACK_SLOTS 8192
#define VM_SAFEPOINT_INTERVAL 100000ULL

void vm_init(VMState *vm) {
    memset(vm, 0, sizeof(*vm));
    vm->stack_base = (Oop *)calloc(VM_VALUE_STACK_SLOTS, sizeof(Oop));
    vm->stack_top  = vm->stack_base + VM_VALUE_STACK_SLOTS;
    vm->frame_base = (VMFrame *)calloc(VM_FRAME_STACK_SLOTS, sizeof(VMFrame));
    vm->frame_limit = vm->frame_base + VM_FRAME_STACK_SLOTS;
    vm->safepoint_countdown = VM_SAFEPOINT_INTERVAL;
}

void vm_destroy(VMState *vm) {
    for (uint32_t i = 0; i < vm->num_objects; i++) {
        free(vm->objects[i]);
    }
    free(vm->stack_base);
    free(vm->frame_base);
    memset(vm, 0, sizeof(*vm));
}

void vm_register_method(VMState *vm, CompiledMethod *m) {
    if (vm->num_methods >= MAX_METHODS) {
        fprintf(stderr, "vm_register_method: table full\n");
        abort();
    }
    vm->methods[vm->num_methods++] = m;
}

void vm_reset_ics(VMState *vm) {
    for (uint32_t i = 0; i < vm->num_methods; i++) {
        CompiledMethod *m = vm->methods[i];
        for (uint32_t j = 0; j < m->num_ics; j++) {
            m->ics[j].cached_class = 0;
            m->ics[j].cached_method = NULL;
            m->ics[j].cached_entry = NULL;
        }
    }
    vm->ic_misses = 0;
    vm->safepoint_hits = 0;
    vm->slow_path_calls = 0;
    vm->safepoint_countdown = VM_SAFEPOINT_INTERVAL;
}

VMObject *vm_alloc_object(VMState *vm, uint32_t class_index, uint32_t num_slots) {
    VMObject *obj = (VMObject *)calloc(1, sizeof(VMObject) + (size_t)num_slots * sizeof(Oop));
    if (!obj) abort();
    obj->class_index = class_index;
    obj->num_slots = num_slots;
    for (uint32_t i = 0; i < num_slots; i++) {
        obj->slots[i] = OOP_NIL;
    }
    if (vm->num_objects < MAX_OBJECTS) {
        vm->objects[vm->num_objects++] = obj;
    }
    return obj;
}

VMObject *vm_alloc_array(VMState *vm, uint32_t num_slots, Oop fill) {
    VMObject *obj = vm_alloc_object(vm, CLASS_ARRAY, num_slots);
    for (uint32_t i = 0; i < num_slots; i++) {
        obj->slots[i] = fill;
    }
    return obj;
}

CompiledMethod *vm_lookup(VMState *vm, uint32_t class_index, uint32_t selector_id) {
    for (uint32_t i = 0; i < vm->num_methods; i++) {
        CompiledMethod *m = vm->methods[i];
        if (m->owner_class == class_index && m->selector_id == selector_id) {
            return m;
        }
    }
    fprintf(stderr, "DNU: class=%u selector=%u\n", class_index, selector_id);
    abort();
}

/* Simulate a Spur moving GC relocating old_obj to a brand-new heap address.
 * Updates all literal frames AND per-method W^X JIT data pools without ever
 * modifying executable code pages! */
VMObject *vm_gc_relocate_object(VMState *vm, VMObject *old_obj) {
    size_t bytes = sizeof(VMObject) + (size_t)old_obj->num_slots * sizeof(Oop);
    VMObject *new_obj = (VMObject *)malloc(bytes);
    if (!new_obj) abort();
    memcpy(new_obj, old_obj, bytes);

    Oop old_oop = (Oop)(uintptr_t)old_obj;
    Oop new_oop = (Oop)(uintptr_t)new_obj;

    /* Update tracked object list */
    for (uint32_t i = 0; i < vm->num_objects; i++) {
        if (vm->objects[i] == old_obj) {
            vm->objects[i] = new_obj;
        } else if (vm->objects[i]) {
            VMObject *other = vm->objects[i];
            for (uint32_t s = 0; s < other->num_slots; s++) {
                if (other->slots[s] == old_oop) other->slots[s] = new_oop;
            }
        }
    }

    /* Update every CompiledMethod literal frame AND W^X Copy-and-Patch data pool */
    for (uint32_t i = 0; i < vm->num_methods; i++) {
        CompiledMethod *m = vm->methods[i];
        for (uint32_t l = 0; l < m->num_literals; l++) {
            if (m->literals[l] == old_oop) {
                m->literals[l] = new_oop;
                if (m->jit_data_pool && m->jit_lit_pool_map[l] > 0) {
                    uint32_t slot = m->jit_lit_pool_map[l] - 1;
                    m->jit_data_pool[slot] = (uint64_t)new_oop;
                }
            }
        }
    }

    /* Poison & free old object to prove nothing stale dereferences it */
    memset(old_obj, 0xDE, bytes);
    free(old_obj);
    vm->gc_count++;
    return new_obj;
}

/* Uniform thisContext-style stack walker across interpreted, JITted & AOT frames */
uint32_t vm_walk_frames(VMState *vm, VMFrame *fp, const uint8_t *ip) {
    uint32_t depth = 0;
    const uint8_t *cur_ip = ip;
    for (VMFrame *f = fp; f != NULL && depth < 32; f = f->caller_fp) {
        vm->last_walk_names[depth] = f->method ? f->method->name : "<root>";
        if (f->method && cur_ip && cur_ip >= f->method->bytecodes &&
            cur_ip <= f->method->bytecodes + f->method->bytecode_len) {
            vm->last_walk_pcs[depth] = (uint32_t)(cur_ip - f->method->bytecodes);
        } else {
            vm->last_walk_pcs[depth] = 0;
        }
        cur_ip = f->caller_ip;
        depth++;
    }
    vm->last_walk_depth = depth;
    return depth;
}

/* -------------------------------------------------------------------------
 * Cold runtime helpers (called out-of-line from lowered LLVM IR handlers)
 * ------------------------------------------------------------------------- */
Oop vm_slow_add(VMState *vm, Oop a, Oop b) {
    vm->slow_path_calls++;
    return SMI_FROM(SMI_TO_I64(a) + SMI_TO_I64(b));
}

Oop vm_slow_sub(VMState *vm, Oop a, Oop b) {
    vm->slow_path_calls++;
    return SMI_FROM(SMI_TO_I64(a) - SMI_TO_I64(b));
}

Oop vm_slow_mul(VMState *vm, Oop a, Oop b) {
    vm->slow_path_calls++;
    return SMI_FROM(SMI_TO_I64(a) * SMI_TO_I64(b));
}

Oop vm_slow_at(VMState *vm, Oop rcvr, Oop idx) {
    vm->slow_path_calls++;
    fprintf(stderr, "vm_slow_at: out of bounds or non-array rcvr=%lld idx=%lld\n",
            (long long)rcvr, (long long)SMI_TO_I64(idx));
    abort();
}

Oop vm_slow_at_put(VMState *vm, Oop rcvr, Oop idx, Oop val) {
    vm->slow_path_calls++;
    (void)val;
    fprintf(stderr, "vm_slow_at_put: out of bounds or non-array rcvr=%lld idx=%lld\n",
            (long long)rcvr, (long long)SMI_TO_I64(idx));
    abort();
}

void vm_safepoint_poll(VMState *vm, VMFrame *fp, const uint8_t *ip) {
    vm->safepoint_hits++;
    vm->safepoint_countdown = VM_SAFEPOINT_INTERVAL;
    /* Exercise uniform frame walking at safepoint (zero-cost in hot path!) */
    if (vm->safepoint_hits == 1 && fp != NULL) {
        vm_walk_frames(vm, fp, ip);
    }
}

CompiledMethod *vm_ic_miss(VMState *vm, ICSlot *ic, uint32_t rcvr_class, uint32_t selector_id) {
    vm->ic_misses++;
    CompiledMethod *target = vm_lookup(vm, rcvr_class, selector_id);
    ic->cached_class  = rcvr_class;
    ic->selector_id   = selector_id;
    ic->cached_method = target;
    ic->cached_entry  = target->active_entry ? target->active_entry : vm->interp_enter_s0;
    return target;
}
