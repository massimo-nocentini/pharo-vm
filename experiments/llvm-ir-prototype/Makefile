# Makefile - Unified LLVM IR Instruction Representation Prototype
#
# Builds & benchmarks all 3 passes from ONE canonical LLVM IR file (build/canonical.ll):
#   Pass 1: Threaded Interpreter (native x86-64 ghccc+musttail, switch, wasm32 musttail & switch)
#   Pass 2: Copy-and-Patch Baseline JIT (x86-64 executable + AArch64 cross-compiled stencils)
#   Pass 3: Offline Whole-Method AOT (native x86-64 & wasm32)

CLANG      ?= clang
LLVM_DIR   ?= $(shell dirname "$$(command -v $(CLANG))")
OPT        ?= $(LLVM_DIR)/opt
LLC        ?= $(LLVM_DIR)/llc
OBJDUMP    ?= $(LLVM_DIR)/llvm-objdump
PYTHON     ?= python3
EMCC       ?= emcc
NODE       ?= node
BUILD      := build

.PHONY: all native wasm aarch64-stencils test clean

all: native aarch64-stencils wasm

$(BUILD):
	mkdir -p $(BUILD)

# ---------------------------------------------------------------------------
# Step 0: Single Source of Truth -> Canonical LLVM IR (build/canonical.ll)
# ---------------------------------------------------------------------------
$(BUILD)/canonical.ll: src/bytecodes.c include/vm_types.h include/vm_intrinsics.h | $(BUILD)
	$(CLANG) -O2 -fno-inline-functions -emit-llvm -S -Iinclude src/bytecodes.c -o $@

$(BUILD)/benchmark_methods.h $(BUILD)/methods.json: tools/methods_spec.py | $(BUILD)
	$(PYTHON) tools/methods_spec.py --header $(BUILD)/benchmark_methods.h --json $(BUILD)/methods.json

# ---------------------------------------------------------------------------
# Pass 1: Threaded Interpreter (ghccc+musttail, switch) - Native & Wasm
# ---------------------------------------------------------------------------
$(BUILD)/interp_threaded_x86_64.ll: $(BUILD)/canonical.ll tools/lower_interpreter.py tools/ir_common.py
	$(PYTHON) tools/lower_interpreter.py $< --target x86_64 --mode threaded -o $@

$(BUILD)/interp_switch_x86_64.ll: $(BUILD)/canonical.ll tools/lower_interpreter.py tools/ir_common.py
	$(PYTHON) tools/lower_interpreter.py $< --target x86_64 --mode switch -o $@

$(BUILD)/interp_switch_tos_x86_64.ll: $(BUILD)/canonical.ll tools/lower_interpreter.py tools/ir_common.py
	$(PYTHON) tools/lower_interpreter.py $< --target x86_64 --mode switch-tos -o $@

$(BUILD)/interp_threaded_x86_64.o: $(BUILD)/interp_threaded_x86_64.ll
	$(OPT) -O3 $< -o $(BUILD)/interp_threaded_x86_64.bc
	$(LLC) -O3 -relocation-model=pic -filetype=obj $(BUILD)/interp_threaded_x86_64.bc -o $@

$(BUILD)/interp_switch_x86_64.o: $(BUILD)/interp_switch_x86_64.ll
	$(OPT) -O3 $< -o $(BUILD)/interp_switch_x86_64.bc
	$(LLC) -O3 -relocation-model=pic -filetype=obj $(BUILD)/interp_switch_x86_64.bc -o $@

$(BUILD)/interp_switch_tos_x86_64.o: $(BUILD)/interp_switch_tos_x86_64.ll
	$(OPT) -O3 $< -o $(BUILD)/interp_switch_tos_x86_64.bc
	$(LLC) -O3 -relocation-model=pic -filetype=obj $(BUILD)/interp_switch_tos_x86_64.bc -o $@

# ---------------------------------------------------------------------------
# Pass 2: Build-Time Copy-and-Patch Stencils (x86-64 AND AArch64!)
# ---------------------------------------------------------------------------
$(BUILD)/stencils_x86_64.ll: $(BUILD)/canonical.ll tools/lower_copy_and_patch.py tools/ir_common.py
	$(PYTHON) tools/lower_copy_and_patch.py $< --target x86_64 -o $@

$(BUILD)/stencils_x86_64.o: $(BUILD)/stencils_x86_64.ll
	$(OPT) -O3 $< -o $(BUILD)/stencils_x86_64.bc
	$(LLC) -mtriple=x86_64-unknown-linux-gnu -relocation-model=pic -code-model=small -function-sections -O3 -filetype=obj $(BUILD)/stencils_x86_64.bc -o $@

$(BUILD)/stencils_x86_64.h: $(BUILD)/stencils_x86_64.o tools/extract_stencils.py
	$(PYTHON) tools/extract_stencils.py $< --arch x86_64 -o $@

$(BUILD)/stencils_aarch64.ll: $(BUILD)/canonical.ll tools/lower_copy_and_patch.py tools/ir_common.py
	$(PYTHON) tools/lower_copy_and_patch.py $< --target aarch64 -o $@

$(BUILD)/stencils_aarch64.o: $(BUILD)/stencils_aarch64.ll
	$(OPT) -O3 $< -o $(BUILD)/stencils_aarch64.bc
	$(LLC) -mtriple=aarch64-unknown-linux-gnu -relocation-model=pic -code-model=small -function-sections -O3 -filetype=obj $(BUILD)/stencils_aarch64.bc -o $@

$(BUILD)/stencils_aarch64.h: $(BUILD)/stencils_aarch64.o tools/extract_stencils.py
	$(PYTHON) tools/extract_stencils.py $< --arch aarch64 -o $@

aarch64-stencils: $(BUILD)/stencils_aarch64.h

# ---------------------------------------------------------------------------
# Pass 3: Offline Whole-Method AOT (Native x86-64 & Wasm)
# ---------------------------------------------------------------------------
$(BUILD)/aot_x86_64.ll: $(BUILD)/canonical.ll $(BUILD)/methods.json tools/lower_aot.py tools/ir_common.py
	$(PYTHON) tools/lower_aot.py $(BUILD)/canonical.ll $(BUILD)/methods.json --target x86_64 -o $@

$(BUILD)/aot_x86_64.o: $(BUILD)/aot_x86_64.ll
	$(OPT) -O3 $< -o $(BUILD)/aot_x86_64.bc
	$(LLC) -O3 -relocation-model=pic -filetype=obj $(BUILD)/aot_x86_64.bc -o $@

# ---------------------------------------------------------------------------
# Native x86-64 Binary (ZERO LLVM dependency at runtime!)
# ---------------------------------------------------------------------------
$(BUILD)/proto_native: src/main.c src/benchmarks.c src/vm_runtime.c src/jit_stitcher.c \
                       $(BUILD)/benchmark_methods.h $(BUILD)/stencils_x86_64.h \
                       $(BUILD)/interp_threaded_x86_64.o $(BUILD)/interp_switch_x86_64.o $(BUILD)/interp_switch_tos_x86_64.o $(BUILD)/aot_x86_64.o
	$(CLANG) -O3 -Wall -Wextra -Iinclude -I$(BUILD) \
		src/main.c src/vm_runtime.c src/jit_stitcher.c \
		$(BUILD)/interp_threaded_x86_64.o $(BUILD)/interp_switch_x86_64.o $(BUILD)/interp_switch_tos_x86_64.o $(BUILD)/aot_x86_64.o \
		-o $@

native: $(BUILD)/proto_native

# ---------------------------------------------------------------------------
# WebAssembly (wasm32) Binary (Pass 1 switch + musttail + Pass 3 AOT)
# ---------------------------------------------------------------------------
$(BUILD)/interp_threaded_wasm32.ll: $(BUILD)/canonical.ll tools/lower_interpreter.py tools/ir_common.py
	$(PYTHON) tools/lower_interpreter.py $< --target wasm32 --mode threaded -o $@

$(BUILD)/interp_switch_wasm32.ll: $(BUILD)/canonical.ll tools/lower_interpreter.py tools/ir_common.py
	$(PYTHON) tools/lower_interpreter.py $< --target wasm32 --mode switch -o $@

$(BUILD)/interp_switch_tos_wasm32.ll: $(BUILD)/canonical.ll tools/lower_interpreter.py tools/ir_common.py
	$(PYTHON) tools/lower_interpreter.py $< --target wasm32 --mode switch-tos -o $@

$(BUILD)/aot_wasm32.ll: $(BUILD)/canonical.ll $(BUILD)/methods.json tools/lower_aot.py tools/ir_common.py
	$(PYTHON) tools/lower_aot.py $(BUILD)/canonical.ll $(BUILD)/methods.json --target wasm32 -o $@

$(BUILD)/interp_threaded_wasm32.o: $(BUILD)/interp_threaded_wasm32.ll
	$(EMCC) -O3 -mtail-call -c $< -o $@

$(BUILD)/interp_switch_wasm32.o: $(BUILD)/interp_switch_wasm32.ll
	$(EMCC) -O3 -c $< -o $@

$(BUILD)/interp_switch_tos_wasm32.o: $(BUILD)/interp_switch_tos_wasm32.ll
	$(EMCC) -O3 -c $< -o $@

$(BUILD)/aot_wasm32.o: $(BUILD)/aot_wasm32.ll
	$(EMCC) -O3 -mtail-call -c $< -o $@

$(BUILD)/proto_wasm.js: wasm/wasm_main.c src/benchmarks.c src/vm_runtime.c \
                        $(BUILD)/benchmark_methods.h \
                        $(BUILD)/interp_threaded_wasm32.o $(BUILD)/interp_switch_wasm32.o $(BUILD)/interp_switch_tos_wasm32.o $(BUILD)/aot_wasm32.o
	$(EMCC) -O3 -mtail-call -Iinclude -I$(BUILD) \
		wasm/wasm_main.c src/vm_runtime.c \
		$(BUILD)/interp_threaded_wasm32.o $(BUILD)/interp_switch_wasm32.o $(BUILD)/interp_switch_tos_wasm32.o $(BUILD)/aot_wasm32.o \
		-sALLOW_MEMORY_GROWTH=1 -o $@

wasm: $(BUILD)/proto_wasm.js

# ---------------------------------------------------------------------------
# Run all tests & benchmarks (native + WebAssembly)
# ---------------------------------------------------------------------------
test: native aarch64-stencils wasm
	./$(BUILD)/proto_native
	@echo ""
	$(NODE) ./$(BUILD)/proto_wasm.js

clean:
	rm -rf $(BUILD)
