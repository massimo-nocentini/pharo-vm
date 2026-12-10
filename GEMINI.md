# Project Memory Notes

## Future Exploration: Unified LLVM IR Instruction Representation
- We are exploring using **build-time LLVM IR** as a single canonical representation for Pharo VM instructions (bytecodes and hot primitives) to eliminate duplication across `StackInterpreter`/`CoInterpreter`, `StackToRegisterMappingCogit` (+ its 6 CPU backends), and `src/emscripten/fastinterp/interpret.inc`.
- Architecture direction: author instructions once (Slang/Smalltalk or constrained C/C++ DSL) -> build-time canonical LLVM IR with VM intrinsics -> automatically lower to (1) a `musttail`/`preserve_none` threaded interpreter (and Wasm interpreter), (2) a build-time Copy-and-Patch baseline JIT with zero runtime LLVM dependency, and (3) optional offline AOT/method-level optimization.
- Full design notes, Pharo-specific constraints (stack caching, uniform frames/`thisContext`, Spur moving GC oops, inline caches/PICs), prototype plan, and open questions are recorded in `docs/LLVMIRInstructionRepresentation.md`. Read that file when revisiting this topic.
