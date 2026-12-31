/* LLVMOrcPlugin.cpp -- Optional external Pharo VM plugin hosting an in-process
 *                      LLVM 23.1.7 ORC LLJIT for dynamic Pass 3 AOT compilation.
 *
 * Trust Model:
 *   - LLVM IR / bitcode compiled by LLVMOrcPlugin runs in-process as native
 *     machine code with direct access to the Spur64 heap and VM state. It has
 *     the SAME trust boundary as FFI calls and native VM plugins: callers MUST
 *     treat compiled IR as trusted native code.
 *   - validateModuleSecurity() is defense-in-depth against malformed,
 *     accidental, or ABI-mismatched IR (blocking inline asm, ctors/dtors, TLS,
 *     custom sections, aliases, prologue/prefix/personality data, unknown
 *     external symbols, and mismatched helper prototypes), NOT a security
 *     sandbox against adversarial IR.
 *
 * Isolation & Safety guarantees:
 *   - Built as an independent shared library (libLLVMOrcPlugin.so / .dylib)
 *     with -fvisibility=hidden, version script / exported_symbols_list, and
 *     zero link-time dependency on libPharoVMCore or pharo.
 *   - Discovers the VM runtime ABI dynamically via dlsym(RTLD_DEFAULT,
 *     "llvmir_orc_vm_interface") in initialiseModule(); fails cleanly if loaded
 *     on a VM built without LLVM_IR_AOT.
 *   - Single-threaded InPlaceTaskDispatcher (zero background compile threads),
 *     JITLink ObjectLinkingLayer, no DynamicLibrarySearchGenerator (explicit
 *     symbol allowlist only: VM symbols + memcpy/memmove/memset/fmod/sqrt).
 *   - Strict IR/bitcode validation before optimization + plugin-injected
 *     active-invocation refcount & hit-counter wrappers + deferred safe
 *     reclamation via ResourceTracker::remove() only when active == 0.
 *   - All extern "C" entry points catch C++ exceptions and LLVM fatal errors
 *     at the plugin boundary so errors fail the primitive instead of aborting
 *     the VM.
 *   - One optional compiler thread (primitiveCompileAsync). At process exit it is
 *     stopped by an exit hook of the VM, before exit() destroys LLVM's statics.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <math.h>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <exception>
#include <fcntl.h>
#include <limits.h>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <pthread.h>
#include <random>
#include <signal.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/CGSCCPassManager.h"
#include "llvm/Analysis/LoopAnalysisManager.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
#include "llvm/ExecutionEngine/Orc/Debugging/DebuggerSupportPlugin.h"
#if defined(__linux__)
#include "llvm/ExecutionEngine/Orc/Debugging/ELFDebugObjectPlugin.h"
#include "llvm/ExecutionEngine/Orc/Debugging/PerfSupportPlugin.h"
#include "llvm/ExecutionEngine/Orc/TargetProcess/JITLoaderPerf.h"
#endif
#include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
#include "llvm/ExecutionEngine/Orc/ObjectTransformLayer.h"
#include "llvm/ExecutionEngine/Orc/SelfExecutorProcessControl.h"
#include "llvm/ExecutionEngine/Orc/TargetProcess/JITLoaderGDB.h"
#include "llvm/ExecutionEngine/Orc/TaskDispatch.h"
#include "llvm/ExecutionEngine/Orc/ThreadSafeModule.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/CallingConv.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/DiagnosticHandler.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/DiagnosticPrinter.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassInstrumentation.h"
#include "llvm/IR/PassManager.h"
#include "llvm/IR/Type.h"
#include "llvm/IR/Verifier.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/OptimizationLevel.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/IPO/AlwaysInliner.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/HotColdSplitting.h"
#include "llvm/Transforms/IPO/Inliner.h"
#include "llvm/Transforms/IPO/SCCP.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar/ADCE.h"
#include "llvm/Transforms/Scalar/ConstraintElimination.h"
#include "llvm/Transforms/Scalar/CorrelatedValuePropagation.h"
#include "llvm/Transforms/Scalar/DeadStoreElimination.h"
#include "llvm/Transforms/Scalar/EarlyCSE.h"
#include "llvm/Transforms/Scalar/GVN.h"
#include "llvm/Transforms/Scalar/GuardWidening.h"
#include "llvm/Transforms/Scalar/IndVarSimplify.h"
#include "llvm/Transforms/Scalar/JumpThreading.h"
#include "llvm/Transforms/Scalar/LICM.h"
#include "llvm/Transforms/Scalar/LoopDeletion.h"
#include "llvm/Transforms/Scalar/LoopPassManager.h"
#include "llvm/Transforms/Scalar/LoopPredication.h"
#include "llvm/Transforms/Scalar/LoopRotation.h"
#include "llvm/Transforms/Scalar/LoopUnrollPass.h"
#include "llvm/Transforms/Scalar/LoopVersioningLICM.h"
#include "llvm/Transforms/Scalar/LowerExpectIntrinsic.h"
#include "llvm/Transforms/Scalar/LowerMatrixIntrinsics.h"
#include "llvm/Transforms/Scalar/LowerWidenableCondition.h"
#include "llvm/Transforms/Scalar/SCCP.h"
#include "llvm/Transforms/Scalar/SROA.h"
#include "llvm/Transforms/Scalar/SimpleLoopUnswitch.h"
#include "llvm/Transforms/Scalar/SimplifyCFG.h"
#include "llvm/Transforms/Utils/LCSSA.h"
#include "llvm/Transforms/Utils/LoopSimplify.h"
#include "llvm/Transforms/Vectorize/LoopVectorize.h"
#include "llvm/Transforms/Vectorize/SLPVectorizer.h"

/* Pharo VM headers (include/pharovm/common is supplied via -iquote in
 * cmake/llvmorc.cmake so common/assert.h never shadows system <assert.h>,
 * keeping NDEBUG aligned with LLVM_ENABLE_ASSERTIONS and ensuring logAssert
 * from libPharoVMCore is never referenced). */
extern "C" {
#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"
#include "llvmir_orc_abi.h"
}

#ifndef LLVMORC_LLVM_VERSION
# define LLVMORC_LLVM_VERSION LLVM_VERSION_STRING
#endif

#ifndef PrimErrLimitExceeded
# define PrimErrLimitExceeded 15
#endif

#define ORC_EXPORT(retType) extern "C" __attribute__((visibility("default"))) retType
#define ORC_ACCESSOR_DEPTH(name) \
    extern "C" __attribute__((visibility("default"))) signed char name##AccessorDepth = 0

namespace {

static struct VirtualMachine *interpreterProxy = nullptr;
static const char *const kModuleName = "LLVMOrcPlugin (e)";

using GetVMInterfaceFn = const LLVMIRVMOrcInterface *(*)(uint32_t);

/* Handle packing: 58 bits total (always non-negative Spur64 SmallInteger < 2^60):
 *   [session:14 (bits 44..57) | gen:16 (bits 28..43) | index:24 (bits 4..27) | kind:4 (bits 0..3)]
 */
enum HandleKind : uint32_t {
    HANDLE_UNIT = 1U,
    HANDLE_SLOT = 2U,
    HANDLE_JOB  = 3U
};

struct UnitCounters {
    alignas(64) uint64_t active = 0;
    std::unique_ptr<uint64_t[]> hits;
    size_t num_entries = 0;

    explicit UnitCounters(size_t n)
        : active(0), hits(new uint64_t[n]()), num_entries(n) {}
};

struct UnitEntry {
    std::string fn_name;
    uint64_t header_oop = 0;
    uint64_t hash = 0;
    uint32_t bc_len = 0;
    void *fn_ptr = nullptr;
    void *e0_ptr = nullptr;
    void *invoke_ptr = nullptr;
};

struct UnitRecord {
    bool in_use = false;
    bool retired = false;
    bool reclaimed = false;
    bool is_speculative = false;
    bool is_uffi = false;
    bool is_extern_c = false;
    bool is_primitive = false;
    bool is_generic_dispatcher = false;
    uint16_t gen = 1;
    uint32_t unit_id = 0;
    uint32_t live_slot_count = 0;
    uint64_t spec_epoch = 0;
    std::string name;
    llvm::orc::JITDylibSP jd;
    llvm::orc::ResourceTrackerSP rt;
    std::unique_ptr<UnitCounters> counters;
    std::vector<UnitEntry> entries;
};

struct SlotHandleRecord {
    bool in_use = false;
    uint16_t gen = 1;
    int32_t raw_slot = -1;
    uint32_t unit_idx = 0;
    uint32_t unit_id = 0;
    uint32_t entry_idx = 0;
};

struct RawSlotEntryRef {
    uint32_t unit_idx = 0;
    uint32_t unit_id = 0;
    uint32_t entry_idx = 0;
    uint32_t slot_handle_idx = 0;
};

static const LLVMIRVMOrcInterface *g_vm_iface = nullptr;
static uint32_t g_vm_abi_version = 0U;
static LLVMIRVMLayoutInfo g_layout = {};

enum class OrcPipelineMode : uint8_t {
    Spur64  = 0U,
    Default = 1U
};

static const char *pipelineModeName(OrcPipelineMode mode) {
    return (mode == OrcPipelineMode::Default) ? "default" : "spur64";
}

static bool g_llvm_targets_initialized = false;
static bool g_fatal_handler_installed = false;
static std::atomic<bool> g_enabled{false};
static bool g_verify_each = false;
static bool g_dump_obj = false;
static std::atomic<bool> g_enable_perf{false};
static std::atomic<bool> g_enable_gdb{false};
static std::atomic<uint8_t> g_pipeline_mode{static_cast<uint8_t>(OrcPipelineMode::Spur64)};
static std::atomic<bool> g_hot_cold_split{true};
static bool g_preserve_most_cold_helpers = false;

static uint16_t g_session_id = 0;
static uint32_t g_session_counter = 0;
static uint32_t g_next_unit_id = 1;

static std::string g_host_triple;
static std::string g_host_cpu;
static std::string g_host_features_str;
static std::vector<std::string> g_host_features_vec;

/* Declared BEFORE g_jit so ExecutionSession's error reporter storage outlives g_jit. */
static std::mutex g_es_err_mutex;
static std::string g_last_es_error;

static std::unique_ptr<llvm::orc::LLJIT> g_jit;
static std::optional<llvm::orc::JITTargetMachineBuilder> g_jtmb;
static std::unordered_set<std::string> g_allowed_extern_syms;

/* Declared AFTER g_jit so static destructors at process exit run BEFORE g_jit. */
struct LoadedLibEntry {
    void *dl_handle = nullptr;
    std::string path;
    llvm::orc::JITDylib *jd = nullptr;
};

static llvm::orc::JITDylib *g_host_process_dylib = nullptr;
static llvm::orc::JITDylib *g_custom_extern_dylib = nullptr;
static std::vector<LoadedLibEntry> g_loaded_libraries;
static uint64_t g_next_lib_id = 0;
static std::unordered_map<std::string, llvm::orc::ResourceTrackerSP> g_custom_extern_trackers;

static std::vector<UnitRecord> g_units;
static std::vector<SlotHandleRecord> g_slot_handles;
static std::unordered_map<int32_t, RawSlotEntryRef> g_raw_slot_to_entry;
static std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> g_generic_disp_owners;

static std::string g_last_error;
static std::atomic<bool> g_llvm_poisoned{false};

using VMPrimPopThenPushFn = void (*)(int64_t, uint64_t);
static VMPrimPopThenPushFn g_vm_prim_pop_then_push = nullptr;

struct InvokePrimitiveScope {
    InvokePrimitiveScope *prev = nullptr;
    int64_t expected_pop_items = 0;
    bool pop_called = false;
    bool bad_pop = false;
    bool has_remapped_result = false;
    sqInt error_code = PrimErrGenericFailure;
    std::string error_msg;

    explicit InvokePrimitiveScope(int64_t expectedItems)
        : prev(s_active), expected_pop_items(expectedItems) {
        s_active = this;
    }

    ~InvokePrimitiveScope() {
        s_active = prev;
        if (has_remapped_result && interpreterProxy) {
            (void)interpreterProxy->popRemappableOop();
            has_remapped_result = false;
        }
    }

    sqInt takeResultOop() {
        if (!has_remapped_result || !interpreterProxy) {
            has_remapped_result = false;
            return 0;
        }
        has_remapped_result = false;
        return interpreterProxy->popRemappableOop();
    }

    static InvokePrimitiveScope *s_active;
};

InvokePrimitiveScope *InvokePrimitiveScope::s_active = nullptr;

static void orcPrimPopThenPush(int64_t nItems, uint64_t oop) {
    if (InvokePrimitiveScope *scope = InvokePrimitiveScope::s_active) {
        if (scope->bad_pop) {
            return;
        }
        if (scope->pop_called) {
            scope->bad_pop = true;
            scope->error_code = PrimErrGenericFailure;
            scope->error_msg = "primitive unit called llvmir_prim_pop_then_push multiple times";
            return;
        }
        if (nItems != scope->expected_pop_items) {
            scope->bad_pop = true;
            scope->error_code = PrimErrBadNumArgs;
            scope->error_msg = "llvmir_prim_pop_then_push nItems (" + std::to_string(nItems)
                             + ") does not match invocation stack depth ("
                             + std::to_string(scope->expected_pop_items) + ")";
            return;
        }
        if (interpreterProxy && interpreterProxy->failed()) {
            return;
        }
        scope->pop_called = true;
        if (interpreterProxy) {
            interpreterProxy->pushRemappableOop(static_cast<sqInt>(oop));
            scope->has_remapped_result = true;
        }
        return;
    }
    if (interpreterProxy) {
        if (interpreterProxy->failed()) {
            return;
        }
        int64_t expected = static_cast<int64_t>(interpreterProxy->methodArgumentCount()) + 1;
        if (nItems != expected) {
            interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
            return;
        }
    }
    if (g_vm_prim_pop_then_push) {
        g_vm_prim_pop_then_push(nItems, oop);
    }
}

static void *orcPrimWritableBytesData(uint64_t oopU64, int64_t *outLen) {
    if (!interpreterProxy) {
        return nullptr;
    }
    sqInt oop = static_cast<sqInt>(oopU64);
    if (interpreterProxy->isImmediate(oop) || !interpreterProxy->isBytes(oop)) {
        return nullptr;
    }
    if (interpreterProxy->fetchClassOf(oop) != interpreterProxy->classByteArray()) {
        return nullptr;
    }
    if (interpreterProxy->isOopImmutable && interpreterProxy->isOopImmutable(oop)) {
        return nullptr;
    }
    if (((*reinterpret_cast<const uint64_t *>(static_cast<uintptr_t>(oop))) & 0x800000ULL) != 0ULL) {
        return nullptr;
    }
    sqInt sz = interpreterProxy->byteSizeOf(oop);
    if (sz < 0) {
        return nullptr;
    }
    void *ptr = interpreterProxy->firstIndexableField(oop);
    if (!ptr) {
        return nullptr;
    }
    if (outLen) {
        *outLen = static_cast<int64_t>(sz);
    }
    return ptr;
}

/* Persistent disk ObjectCache state (guarded by g_cache_mutex).
 * Policy version 8: Spur64 parameter/pointer/cold-helper attributes,
 * safepoint-scoped !invariant.group + @llvm.launder/strip.invariant.group,
 * multi-method PIC cluster IPSCCP + ModuleInlinerWrapperPass + SROA,
 * ConstraintEliminationPass, non-trivial SimpleLoopUnswitchPass at -O3,
 * and LoopVersioningLICMPass before LoopVectorizePass. */
static constexpr uint64_t kDefaultCacheMaxBytes = 128ULL * 1024ULL * 1024ULL;
static constexpr uint32_t kOrcCachePolicyVersion = 9U; /* 9: objects emitted despite an LLVM error are no longer trusted */
static constexpr char kOrcObjMagic[8] = { 'P', 'O', 'R', 'C', '0', '0', '0', '2' };
static constexpr size_t kOrcObjDigestOffset = 8U + 4U + 4U + 4U + 8U; /* 28 bytes */
static constexpr size_t kOrcObjHeaderSize = kOrcObjDigestOffset + 32U; /* 60 bytes */
static constexpr size_t kMaxOrcObjFileSize = 256U * 1024U * 1024U;

static std::mutex g_cache_mutex;
static bool g_cache_enabled = false;
static std::string g_cache_dir;
static uint64_t g_cache_max_bytes = kDefaultCacheMaxBytes;
static uint64_t g_cache_hits = 0;
static uint64_t g_cache_misses = 0;
static uint64_t g_cache_stores = 0;
static std::atomic<uint64_t> g_cache_tmp_seq{0};

/* Immutable snapshot captured on VM thread for thread-safe compilation. */
struct CompileEnvSnapshot {
    llvm::Triple target_triple;
    llvm::DataLayout data_layout{""};
    std::optional<llvm::orc::JITTargetMachineBuilder> jtmb;
    std::unordered_set<std::string> allowed_extern_syms;
    uint64_t layout_hash = 0;
    bool emit_e0 = false;
    bool verify_each = false;
    OrcPipelineMode pipeline_mode = OrcPipelineMode::Spur64;
    bool hot_cold_split = true;
    bool preserve_most_cold_helpers = false;
    std::string host_triple;
    std::string host_cpu;
    std::string host_features_str;
    bool cache_enabled = false;
    std::string cache_dir;
    uint64_t cache_max_bytes = kDefaultCacheMaxBytes;
};

struct CompiledObjectResult {
    bool ok = false;
    bool cache_hit = false;
    bool is_speculative = false;
    bool is_uffi = false;
    bool is_extern_c = false;
    bool is_primitive = false;
    bool is_generic_dispatcher = false;
    uint64_t spec_epoch = 0;
    sqInt error_code = PrimErrGenericFailure;
    std::string error_msg;
    std::string obj_bytes;
    std::vector<UnitEntry> entries;
};

/* Background OS-thread compilation queue (guarded by g_async_mutex). */
static constexpr size_t kMaxAsyncJobs = 64U;

enum class AsyncJobStatus : uint8_t {
    FREE      = 0,
    QUEUED    = 1,
    COMPILING = 2,
    READY     = 3,
    FAILED    = 4,
    CANCELLED = 5
};

struct AsyncJobRecord {
    AsyncJobStatus status = AsyncJobStatus::FREE;
    uint16_t gen = 1;
    bool cancel_requested = false;
    bool polled_cancelled = false;
    bool is_bitcode = false;
    int opt_level = 2;
    sqInt sema_index = 0;
    uint64_t cancel_seq = 0;

    std::string src_bytes;
    std::string unit_name;
    CompileEnvSnapshot env;
    CompiledObjectResult result;
};

static std::mutex g_async_mutex;
static std::condition_variable g_async_cv;
static std::array<AsyncJobRecord, kMaxAsyncJobs> g_async_jobs;
static std::deque<uint32_t> g_async_queue;
static bool g_async_worker_started = false;
static bool g_async_shutdown = false;
static std::atomic<bool> g_async_exiting{false};
static uint64_t g_async_cancel_seq = 0;
static std::once_flag g_async_atexit_once;
static pthread_t g_async_worker{};
static pid_t g_async_worker_pid = 0;                 /* a fork()ed child has no worker thread */
static std::atomic<bool> g_async_worker_alive{false}; /* false once the worker is past all LLVM code */
static std::atomic<bool> g_async_abort{false};        /* abandon the job being compiled (module unload) */

/* The VM thread is inside a primitive of this plugin, hence possibly inside LLVM.
 * g_primitive_thread is valid while g_in_primitive is true. */
static std::atomic<bool> g_in_primitive{false};
static std::atomic<uint32_t> g_in_primitive_depth{0};
static pthread_t g_primitive_thread{};

/* How long a quitting VM waits for a compilation to stop (PHARO_LLVM_ORC_EXIT_WAIT_MS). */
static constexpr long kDefaultExitWaitMs = 1000;
static constexpr long kMaxExitWaitMs = 60000;
static long g_exit_wait_ms = kDefaultExitWaitMs;

/* VM core exit hooks (src/utils.c), looked up dynamically: absent in older VMs. */
typedef int (*VMExitHookFn)(void);
typedef int (*RegisterExitHookFn)(VMExitHookFn);

static bool stopCompilationForExit() noexcept;

/* Runs inside ioExitWithErrorCode(), before exit(). Answers 0 when LLVM code is
 * still running: the VM must then leave without running static destructors. */
static int orcVMExitHook(void) {
    return stopCompilationForExit() ? 1 : 0;
}

/* Backstop for a process that calls exit() without going through the VM's exit
 * hooks. It cannot replace them: LLVM creates function-local statics while it
 * compiles (value type tables, X86 fold tables, ...), so their destructors are
 * registered after this handler and exit() runs them BEFORE it, under the feet
 * of the worker. If LLVM does not stop in time, leave before more of its state
 * is destroyed (the exit status is not known here). */
static void orcAtExitStopAsyncWorker() {
    if (!stopCompilationForExit()) {
        _exit(EXIT_FAILURE);
    }
}

struct AsyncWorkerAutoStop {
    ~AsyncWorkerAutoStop() noexcept {
        orcAtExitStopAsyncWorker();
    }
};
static AsyncWorkerAutoStop g_async_auto_stop;

struct LLVMFatalErrorException : public std::runtime_error {
    explicit LLVMFatalErrorException(const char *msg)
        : std::runtime_error(msg ? msg : "LLVM fatal error") {}
};

/* Best-effort fatal error interception: unwinding through LLVM frames built
 * with -fno-exceptions is best-effort (and may terminate on some builds);
 * setting g_llvm_poisoned + disabling g_enabled ensures all subsequent
 * compile/enable attempts fail cleanly even if control returns to the VM. */
static void orcFatalErrorHandler(void * /*userData*/,
                                 const char *reason,
                                 bool /*genCrashDiag*/) {
    g_llvm_poisoned.store(true, std::memory_order_release);
    g_enabled.store(false, std::memory_order_release);
    const char *msg = (reason && *reason) ? reason : "LLVM fatal error";
    std::string full = std::string("LLVM fatal error: ") + msg;
    throw LLVMFatalErrorException(full.c_str());
}

static inline uint16_t nextGen(uint16_t g) {
    if (++g == 0U) {
        g = 1U;
    }
    return g;
}

static inline int64_t packHandle(uint16_t session, uint16_t gen, uint32_t index, HandleKind kind) {
    uint64_t h = (static_cast<uint64_t>(session & 0x3FFFU) << 44)
               | (static_cast<uint64_t>(gen & 0xFFFFU) << 28)
               | (static_cast<uint64_t>(index & 0xFFFFFFU) << 4)
               | (static_cast<uint64_t>(kind & 0xFU));
    return static_cast<int64_t>(h);
}

static inline bool unpackHandle(int64_t raw, HandleKind expectedKind,
                                uint32_t &outIndex, uint16_t &outGen) {
    if (raw < 0) {
        g_last_error = "invalid negative handle";
        return false;
    }
    uint64_t h = static_cast<uint64_t>(raw);
    if ((h >> 58) != 0ULL) {
        g_last_error = "invalid handle (out of 58-bit range)";
        return false;
    }
    uint16_t session = static_cast<uint16_t>((h >> 44) & 0x3FFFU);
    uint16_t gen = static_cast<uint16_t>((h >> 28) & 0xFFFFU);
    uint32_t index = static_cast<uint32_t>((h >> 4) & 0xFFFFFFU);
    uint32_t kind = static_cast<uint32_t>(h & 0xFU);

    if (session != g_session_id) {
        g_last_error = "stale handle (session mismatch; image restarted?)";
        return false;
    }
    if (kind != static_cast<uint32_t>(expectedKind)) {
        g_last_error = "handle kind mismatch";
        return false;
    }
    outIndex = index;
    outGen = gen;
    return true;
}

static inline sqInt failWith(sqInt errCode, const std::string &msg) {
    g_last_error = msg;
    return interpreterProxy->primitiveFailFor(errCode);
}

static inline sqInt failWithCurrent(sqInt errCode) {
    return interpreterProxy->primitiveFailFor(errCode);
}

/* Marks the VM thread as being inside this plugin (re-entrant across FFI callbacks). */
struct InPrimitiveScope {
    InPrimitiveScope() {
        if (g_in_primitive_depth.fetch_add(1U, std::memory_order_seq_cst) == 0U) {
            g_primitive_thread = pthread_self();
            g_in_primitive.store(true, std::memory_order_seq_cst);
        }
    }
    ~InPrimitiveScope() {
        if (g_in_primitive_depth.fetch_sub(1U, std::memory_order_seq_cst) == 1U) {
            g_in_primitive.store(false, std::memory_order_seq_cst);
        }
    }
};

template <typename Fn>
static sqInt runPrimitiveGuarded(Fn &&fn) {
    InPrimitiveScope inPrimitive;
    if (g_async_exiting.load(std::memory_order_seq_cst)) {
        /* Another thread is already in exit(). */
        return interpreterProxy->primitiveFailFor(PrimErrNoModification);
    }
    try {
        return fn();
    } catch (const LLVMFatalErrorException &ex) {
        g_llvm_poisoned.store(true, std::memory_order_release);
        g_enabled.store(false, std::memory_order_release);
        try {
            g_last_error = (ex.what() && *ex.what())
                ? ex.what()
                : "LLVM fatal error in LLVMOrcPlugin (plugin poisoned)";
        } catch (...) {
        }
        return interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
    } catch (const std::bad_alloc &) {
        try {
            g_last_error = "out of memory (std::bad_alloc) in LLVMOrcPlugin";
        } catch (...) {
        }
        return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
    } catch (const std::exception &ex) {
        try {
            g_last_error = (ex.what() && *ex.what())
                ? ex.what()
                : "C++ exception in LLVMOrcPlugin";
        } catch (...) {
        }
        return interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
    } catch (...) {
        try {
            g_last_error = "Unhandled C++ exception in LLVMOrcPlugin";
        } catch (...) {
        }
        return interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
    }
}

static sqInt makeByteString(const char *bytes, size_t len) {
    sqInt oop = interpreterProxy->instantiateClassindexableSize(
        interpreterProxy->classString(), static_cast<sqInt>(len));
    if (!oop) {
        return 0;
    }
    if (len > 0) {
        std::memcpy(interpreterProxy->firstIndexableField(oop), bytes, len);
    }
    return oop;
}

static sqInt makeByteString(const std::string &s) {
    return makeByteString(s.data(), s.size());
}

static sqInt makeHex64String(uint64_t v) {
    char buf[24];
    int n = std::snprintf(buf, sizeof(buf), "0x%016llx",
                          static_cast<unsigned long long>(v));
    if (n < 0) n = 0;
    return makeByteString(buf, static_cast<size_t>(n));
}

static sqInt makeUInt64(uint64_t value) {
    static constexpr uint64_t kMaxSpur64SmallInt = 0x0FFFFFFFFFFFFFFFULL;
    if (value <= kMaxSpur64SmallInt) {
        return interpreterProxy->integerObjectOf(static_cast<sqInt>(value));
    }
    /* On Spur64, any value > MaxSmallInteger (2^60 - 1) has non-zero top byte,
     * so an 8-byte LargePositiveInteger is always normalized. */
    sqInt oop = interpreterProxy->instantiateClassindexableSize(
        interpreterProxy->classLargePositiveInteger(), 8);
    if (!oop) {
        return 0;
    }
    auto *bytes = static_cast<uint8_t *>(interpreterProxy->firstIndexableField(oop));
    for (int i = 0; i < 8; i++) {
        bytes[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFU);
    }
    return oop;
}

static bool extractBytes(sqInt oop, std::string &out) {
    if (interpreterProxy->isImmediate(oop) || !interpreterProxy->isBytes(oop)) {
        return false;
    }
    sqInt sz = interpreterProxy->byteSizeOf(oop);
    if (sz < 0) {
        return false;
    }
    void *ptr = interpreterProxy->firstIndexableField(oop);
    /* CompiledMethod has isBytes == true, but firstIndexableField returns NULL. */
    if (sz > 0 && !ptr) {
        return false;
    }
    out.assign(static_cast<const char *>(ptr), static_cast<size_t>(sz));
    return true;
}

static bool parseHex64(llvm::StringRef s, uint64_t &out) {
    s = s.trim();
    if (s.starts_with_insensitive("0x")) {
        s = s.drop_front(2);
    }
    if (s.empty() || s.size() > 16) {
        return false;
    }
    uint64_t val = 0;
    for (char c : s) {
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint64_t>(10 + (c - 'a'));
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint64_t>(10 + (c - 'A'));
        } else {
            return false;
        }
        val = (val << 4) | digit;
    }
    out = val;
    return true;
}

static uint32_t tryReclaimRetired() {
    if (g_llvm_poisoned.load(std::memory_order_acquire)) {
        return 0;
    }
    uint32_t reclaimed = 0;
    for (UnitRecord &u : g_units) {
        if (!u.in_use || !u.retired || u.reclaimed) {
            continue;
        }
        if (u.counters && u.counters->active != 0ULL) {
            continue;
        }
        /* Reclaim VM generic-dispatcher and primitive pointers first (active == 0)
         * before unmapping ORC JITDylib code pages so VM tables never hold freed code addresses. */
        if (g_vm_iface) {
            if (g_vm_abi_version >= LLVMIR_ORC_ABI_VERSION
             && g_vm_iface->reclaim_unit_generic_dispatchers) {
                g_vm_iface->reclaim_unit_generic_dispatchers(u.unit_id);
            }
            if (g_vm_abi_version >= LLVMIR_ORC_ABI_VERSION_V3
             && g_vm_iface->reclaim_unit_primitives) {
                g_vm_iface->reclaim_unit_primitives(u.unit_id);
            }
        }
        bool removeOk = true;
        if (u.rt) {
            llvm::Error err = u.rt->remove();
            if (err) {
                removeOk = false;
                /* Best-effort: consume error without crashing. */
                llvm::consumeError(std::move(err));
            }
            u.rt.reset();
        }
        if (removeOk && g_vm_iface && g_vm_iface->reclaim_unit_slots) {
            g_vm_iface->reclaim_unit_slots(u.unit_id);
        }
        if (u.jd && g_jit) {
            llvm::Error err = g_jit->getExecutionSession().removeJITDylib(*u.jd);
            if (err) {
                llvm::consumeError(std::move(err));
            }
            u.jd.reset();
        }
        u.counters.reset();
        u.entries.clear();
        u.name.clear();
        u.live_slot_count = 0U;
        u.reclaimed = true;
        u.in_use = false;
        u.retired = false;
        u.is_speculative = false;
        u.is_uffi = false;
        u.is_extern_c = false;
        u.is_primitive = false;
        u.is_generic_dispatcher = false;
        u.spec_epoch = 0ULL;
        u.gen = nextGen(u.gen);
        reclaimed++;
    }
    return reclaimed;
}

static void initHostInfo() {
    g_host_triple = llvm::sys::getProcessTriple();
    g_host_cpu = llvm::sys::getHostCPUName().str();
    if (g_host_cpu.empty()) {
        g_host_cpu = "generic";
    }
    g_host_features_vec.clear();
    g_host_features_str.clear();
    llvm::StringMap<bool, llvm::MallocAllocator> feats = llvm::sys::getHostCPUFeatures();
    std::vector<std::string> enabledFeats;
    for (const auto &kv : feats) {
        std::string f = (kv.getValue() ? "+" : "-") + kv.getKey().str();
        g_host_features_vec.push_back(f);
        if (kv.getValue()) {
            enabledFeats.push_back("+" + kv.getKey().str());
        }
    }
    std::sort(enabledFeats.begin(), enabledFeats.end());
    for (size_t i = 0; i < enabledFeats.size(); i++) {
        if (i > 0) g_host_features_str.push_back(',');
        g_host_features_str += enabledFeats[i];
    }
}

enum class HelperArgTy : uint8_t {
    Void,
    Ptr,
    I8,
    I32,
    I64,
    Float,
    Double
};

static_assert(sizeof(int) == sizeof(int32_t), "C int must match 32-bit i32 ABI");

#define LLVMORC_C99_MATH_UNARY_LIST(M) \
    M(sin) M(cos) M(tan) M(asin) M(acos) M(atan) \
    M(sinh) M(cosh) M(tanh) M(asinh) M(acosh) M(atanh) \
    M(exp) M(exp2) M(expm1) M(log) M(log10) M(log2) M(log1p) \
    M(sqrt) M(cbrt) M(erf) M(erfc) M(tgamma) M(lgamma) \
    M(ceil) M(floor) M(trunc) M(round) M(rint) M(nearbyint) M(fabs)

#define LLVMORC_C99_MATH_BINARY_LIST(M) \
    M(atan2) M(pow) M(hypot) M(fmod) M(remainder) \
    M(copysign) M(fdim) M(fmax) M(fmin) M(nextafter)

#define LLVMORC_EXPAND_UNARY_PAIR(fn) \
    LLVMORC_MATH_X(fn,     double (*)(double), HelperArgTy::Double, 1, HelperArgTy::Double) \
    LLVMORC_MATH_X(fn##f,  float (*)(float),   HelperArgTy::Float,  1, HelperArgTy::Float)

#define LLVMORC_EXPAND_BINARY_PAIR(fn) \
    LLVMORC_MATH_X(fn,     double (*)(double, double), HelperArgTy::Double, 2, HelperArgTy::Double, HelperArgTy::Double) \
    LLVMORC_MATH_X(fn##f,  float (*)(float, float),    HelperArgTy::Float,  2, HelperArgTy::Float,  HelperArgTy::Float)

#define LLVMORC_ALL_STATIC_C99_MATH() \
    LLVMORC_C99_MATH_UNARY_LIST(LLVMORC_EXPAND_UNARY_PAIR) \
    LLVMORC_C99_MATH_BINARY_LIST(LLVMORC_EXPAND_BINARY_PAIR) \
    LLVMORC_MATH_X(fma,     double (*)(double, double, double), HelperArgTy::Double, 3, HelperArgTy::Double, HelperArgTy::Double, HelperArgTy::Double) \
    LLVMORC_MATH_X(fmaf,    float (*)(float, float, float),     HelperArgTy::Float,  3, HelperArgTy::Float,  HelperArgTy::Float,  HelperArgTy::Float) \
    LLVMORC_MATH_X(ldexp,   double (*)(double, int),            HelperArgTy::Double, 2, HelperArgTy::Double, HelperArgTy::I32) \
    LLVMORC_MATH_X(ldexpf,  float (*)(float, int),              HelperArgTy::Float,  2, HelperArgTy::Float,  HelperArgTy::I32) \
    LLVMORC_MATH_X(scalbn,  double (*)(double, int),            HelperArgTy::Double, 2, HelperArgTy::Double, HelperArgTy::I32) \
    LLVMORC_MATH_X(scalbnf, float (*)(float, int),              HelperArgTy::Float,  2, HelperArgTy::Float,  HelperArgTy::I32) \
    LLVMORC_MATH_X(frexp,   double (*)(double, int *),          HelperArgTy::Double, 2, HelperArgTy::Double, HelperArgTy::Ptr) \
    LLVMORC_MATH_X(frexpf,  float (*)(float, int *),            HelperArgTy::Float,  2, HelperArgTy::Float,  HelperArgTy::Ptr) \
    LLVMORC_MATH_X(modf,    double (*)(double, double *),       HelperArgTy::Double, 2, HelperArgTy::Double, HelperArgTy::Ptr) \
    LLVMORC_MATH_X(modff,   float (*)(float, float *),          HelperArgTy::Float,  2, HelperArgTy::Float,  HelperArgTy::Ptr)

#define LLVMORC_ALL_DLSYM_HELPERS(X) \
    X("bzero",      HelperArgTy::Void,   2, HelperArgTy::Ptr, HelperArgTy::I64) \
    X("__bzero",    HelperArgTy::Void,   2, HelperArgTy::Ptr, HelperArgTy::I64) \
    X("sincos",     HelperArgTy::Void,   3, HelperArgTy::Double, HelperArgTy::Ptr, HelperArgTy::Ptr) \
    X("sincosf",    HelperArgTy::Void,   3, HelperArgTy::Float,  HelperArgTy::Ptr, HelperArgTy::Ptr) \
    X("exp10",      HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("exp10f",     HelperArgTy::Float,  1, HelperArgTy::Float) \
    X("__exp10",    HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("__exp10f",   HelperArgTy::Float,  1, HelperArgTy::Float) \
    X("j0",         HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("j1",         HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("y0",         HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("y1",         HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("jn",         HelperArgTy::Double, 2, HelperArgTy::I32, HelperArgTy::Double) \
    X("yn",         HelperArgTy::Double, 2, HelperArgTy::I32, HelperArgTy::Double) \
    X("roundeven",  HelperArgTy::Double, 1, HelperArgTy::Double) \
    X("roundevenf", HelperArgTy::Float,  1, HelperArgTy::Float)

static bool ensureJIT() {
    if (g_llvm_poisoned.load(std::memory_order_acquire)) {
        g_last_error = "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM";
        return false;
    }
    if (g_jit) {
        return true;
    }
    if (!g_vm_iface) {
        g_last_error = "VM ORC interface not initialized";
        return false;
    }

    auto epcExp = llvm::orc::SelfExecutorProcessControl::Create(
        nullptr, std::make_unique<llvm::orc::InPlaceTaskDispatcher>());
    if (!epcExp) {
        g_last_error = "SelfExecutorProcessControl::Create failed: " +
                       llvm::toString(epcExp.takeError());
        return false;
    }

    auto jtmbExp = llvm::orc::JITTargetMachineBuilder::detectHost();
    if (!jtmbExp) {
        g_last_error = "JITTargetMachineBuilder::detectHost failed: " +
                       llvm::toString(jtmbExp.takeError());
        return false;
    }

    llvm::orc::JITTargetMachineBuilder jtmb = std::move(*jtmbExp);
    jtmb.setCPU(g_host_cpu);
    if (!g_host_features_vec.empty()) {
        jtmb.addFeatures(g_host_features_vec);
    }
    jtmb.setRelocationModel(llvm::Reloc::PIC_);
    jtmb.setCodeGenOptLevel(llvm::CodeGenOptLevel::Aggressive);

    /* Keep a copy of JTMB for constructing host TargetMachine during PassBuilder
     * and relocatable .o codegen (both on VM thread and background worker thread). */
    g_jtmb = jtmb;

    const bool wantPerf = g_enable_perf.load(std::memory_order_relaxed);
    const bool wantGdb  = g_enable_gdb.load(std::memory_order_relaxed);

    auto jitExp = llvm::orc::LLJITBuilder()
        .setExecutorProcessControl(std::move(*epcExp))
        .setJITTargetMachineBuilder(std::move(jtmb))
        .setLinkProcessSymbolsByDefault(false)
        .setSupportConcurrentCompilation(false)
        .setPlatformSetUp(llvm::orc::setUpInactivePlatform)
        .setObjectLinkingLayerCreator(
            [wantPerf, wantGdb](llvm::orc::ExecutionSession &ES,
                                llvm::jitlink::JITLinkMemoryManager &MemMgr)
                -> llvm::Expected<std::unique_ptr<llvm::orc::ObjectLayer>> {
              auto objLayer = std::make_unique<llvm::orc::ObjectLinkingLayer>(ES, MemMgr);

              if (wantPerf || wantGdb) {
                /* Private isolated JITDylib holding ONLY LLVM's in-process JIT
                 * profiler/debugger loader callbacks (never in MainJITDylib's
                 * link order so user IR cannot reference them). */
                llvm::orc::JITDylib &dbgJD = ES.createBareJITDylib("__pharo_orc_debug_rt");
                llvm::orc::SymbolMap dbgSyms;
                auto addDbgSym = [&](const char *name, void *addr) {
                  if (!name || !addr) return;
                  dbgSyms[ES.intern(name)] = llvm::orc::ExecutorSymbolDef(
                      llvm::orc::ExecutorAddr::fromPtr(addr),
                      llvm::JITSymbolFlags::Exported);
                  std::string prefixed = std::string("_") + name;
                  dbgSyms[ES.intern(prefixed)] = llvm::orc::ExecutorSymbolDef(
                      llvm::orc::ExecutorAddr::fromPtr(addr),
                      llvm::JITSymbolFlags::Exported);
                };
#if defined(__linux__)
                addDbgSym("llvm_orc_registerJITLoaderPerfStart",
                          reinterpret_cast<void *>(&llvm_orc_registerJITLoaderPerfStart));
                addDbgSym("llvm_orc_registerJITLoaderPerfEnd",
                          reinterpret_cast<void *>(&llvm_orc_registerJITLoaderPerfEnd));
                addDbgSym("llvm_orc_registerJITLoaderPerfImpl",
                          reinterpret_cast<void *>(&llvm_orc_registerJITLoaderPerfImpl));
#endif
                addDbgSym("llvm_orc_registerJITLoaderGDBAllocAction",
                          reinterpret_cast<void *>(&llvm_orc_registerJITLoaderGDBAllocAction));

                if (llvm::Error defErr = dbgJD.define(
                        llvm::orc::absoluteSymbols(std::move(dbgSyms)))) {
                  std::string warn = "debug runtime symbol setup failed: " +
                                     llvm::toString(std::move(defErr));
                  std::fprintf(stderr, "LLVMOrcPlugin: %s\n", warn.c_str());
                  return llvm::make_error<llvm::StringError>(
                      warn, llvm::inconvertibleErrorCode());
                } else {
#if defined(__linux__)
                  if (wantPerf) {
                    auto perfExp = llvm::orc::PerfSupportPlugin::Create(
                        ES.getExecutorProcessControl(), dbgJD,
                        /*EmitDebugInfo=*/false, /*EmitUnwindInfo=*/true);
                    if (perfExp) {
                      objLayer->addPlugin(std::move(*perfExp));
                    } else {
                      std::string warn = "PerfSupportPlugin setup failed: " +
                                         llvm::toString(perfExp.takeError());
                      std::fprintf(stderr, "LLVMOrcPlugin: %s\n", warn.c_str());
                      return llvm::make_error<llvm::StringError>(
                          warn, llvm::inconvertibleErrorCode());
                    }
                  }
                  if (wantGdb) {
                    llvm::Error gdbErr = llvm::Error::success();
                    auto elfDbg = std::make_shared<llvm::orc::ELFDebugObjectPlugin>(
                        ES, /*RequireDebugSections=*/false,
                        /*AutoRegisterCode=*/true, gdbErr);
                    if (gdbErr) {
                      std::string warn = "ELFDebugObjectPlugin setup failed: " +
                                         llvm::toString(std::move(gdbErr));
                      std::fprintf(stderr, "LLVMOrcPlugin: %s\n", warn.c_str());
                      return llvm::make_error<llvm::StringError>(
                          warn, llvm::inconvertibleErrorCode());
                    }
                    objLayer->addPlugin(std::move(elfDbg));
                  }
#elif defined(__APPLE__)
                  if (wantGdb) {
                    auto gdbExp = llvm::orc::GDBJITDebugInfoRegistrationPlugin::Create(
                        ES, dbgJD, ES.getExecutorProcessControl().getTargetTriple());
                    if (gdbExp) {
                      objLayer->addPlugin(std::move(*gdbExp));
                    } else {
                      std::string warn = "GDBJITDebugInfoRegistrationPlugin setup failed: " +
                                         llvm::toString(gdbExp.takeError());
                      std::fprintf(stderr, "LLVMOrcPlugin: %s\n", warn.c_str());
                      return llvm::make_error<llvm::StringError>(
                          warn, llvm::inconvertibleErrorCode());
                    }
                  }
                  if (wantPerf) {
                    std::fprintf(stderr, "LLVMOrcPlugin: PerfSupportPlugin is only supported on Linux\n");
                  }
#else
                  (void)wantPerf;
                  (void)wantGdb;
#endif
                }
              }

              return objLayer;
            })
        .create();
    if (!jitExp) {
        g_jtmb.reset();
        g_last_error = "LLJITBuilder::create failed: " +
                       llvm::toString(jitExp.takeError());
        return false;
    }

    std::unique_ptr<llvm::orc::LLJIT> J = std::move(*jitExp);

    J->getExecutionSession().setErrorReporter([](llvm::Error Err) {
        std::string s = llvm::toString(std::move(Err));
        std::lock_guard<std::mutex> lk(g_es_err_mutex);
        if (!g_last_es_error.empty()) {
            g_last_es_error += "; ";
        }
        g_last_es_error += s;
    });

    /* Optional object dump transform (controlled by primitiveSetOption 'dumpObj').
     * Uses mkstemp() in TMPDIR (falling back to /tmp) to avoid predictable paths
     * and symlink races. */
    J->getObjTransformLayer().setTransform(
        [](std::unique_ptr<llvm::MemoryBuffer> Obj)
            -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> {
          if (g_dump_obj && Obj) {
            const char *tmpDir = std::getenv("TMPDIR");
            std::string dir = (tmpDir && *tmpDir) ? std::string(tmpDir) : std::string("/tmp");
            while (dir.size() > 1 && dir.back() == '/') {
              dir.pop_back();
            }
            std::string tmpl = dir + "/llvmorc_unit_XXXXXX";
            std::vector<char> pathBuf(tmpl.begin(), tmpl.end());
            pathBuf.push_back('\0');
            int fd = mkstemp(pathBuf.data());
            if (fd >= 0) {
              llvm::raw_fd_ostream OS(fd, /*shouldClose=*/true);
              OS.write(Obj->getBufferStart(), Obj->getBufferSize());
            }
          }
          return std::move(Obj);
        });

    /* Explicitly define ONLY the VM symbol table + strict C runtime allowlist.
     * No DynamicLibrarySearchGenerator is attached! */
    llvm::orc::SymbolMap syms;
    g_allowed_extern_syms.clear();

    auto addSym = [&](const char *name, void *addr) {
        if (!name || !*name || !addr) {
            return;
        }
        syms[J->mangleAndIntern(name)] = llvm::orc::ExecutorSymbolDef(
            llvm::orc::ExecutorAddr::fromPtr(addr),
            llvm::JITSymbolFlags::Exported);
        g_allowed_extern_syms.insert(name);
    };

    g_vm_prim_pop_then_push = nullptr;
    for (uint32_t i = 0; i < g_vm_iface->num_symbols; i++) {
        const char *symName = g_vm_iface->symbols[i].name;
        void *symAddr = g_vm_iface->symbols[i].addr;
        if (symName && symAddr && std::strcmp(symName, "llvmir_prim_pop_then_push") == 0) {
            g_vm_prim_pop_then_push = reinterpret_cast<VMPrimPopThenPushFn>(symAddr);
            addSym(symName, reinterpret_cast<void *>(&orcPrimPopThenPush));
        } else {
            addSym(symName, symAddr);
        }
    }
    addSym("llvmir_prim_writable_bytes_data",
           reinterpret_cast<void *>(&orcPrimWritableBytesData));

    using MemcpyFn  = void *(*)(void *, const void *, size_t);
    using MemmoveFn = void *(*)(void *, const void *, size_t);
    using MemsetFn  = void *(*)(void *, int, size_t);

    addSym("memcpy",  reinterpret_cast<void *>(static_cast<MemcpyFn>(&std::memcpy)));
    addSym("memmove", reinterpret_cast<void *>(static_cast<MemmoveFn>(&std::memmove)));
    addSym("memset",  reinterpret_cast<void *>(static_cast<MemsetFn>(&std::memset)));

#define LLVMORC_MATH_X(sym, c_fn_ty, ret_hty, nparams, ...) \
    addSym(#sym, reinterpret_cast<void *>(static_cast<c_fn_ty>(&::sym)));
    LLVMORC_ALL_STATIC_C99_MATH()
#undef LLVMORC_MATH_X

#define LLVMORC_DLSYM_ADD(sym_str, ret_hty, nparams, ...) \
    if (void *p = dlsym(RTLD_DEFAULT, sym_str)) { addSym(sym_str, p); }
    LLVMORC_ALL_DLSYM_HELPERS(LLVMORC_DLSYM_ADD)
#undef LLVMORC_DLSYM_ADD

    syms[J->mangleAndIntern("__pharo_orc_active_invoke_scope")] =
        llvm::orc::ExecutorSymbolDef(
            llvm::orc::ExecutorAddr::fromPtr(&InvokePrimitiveScope::s_active),
            llvm::JITSymbolFlags::Exported);

    if (llvm::Error err = J->getMainJITDylib().define(
            llvm::orc::absoluteSymbols(std::move(syms)))) {
        g_jtmb.reset();
        g_last_error = "Failed to define allowed symbols in MainJITDylib: " +
                       llvm::toString(std::move(err));
        return false;
    }

    auto customJDExp = J->createJITDylib("__pharo_custom_externs");
    if (!customJDExp) {
        g_jtmb.reset();
        g_last_error = "Failed to create __pharo_custom_externs JITDylib: " +
                       llvm::toString(customJDExp.takeError());
        return false;
    }

    auto hostJDExp = J->createJITDylib("__pharo_host_process");
    if (!hostJDExp) {
        g_jtmb.reset();
        g_last_error = "Failed to create __pharo_host_process JITDylib: " +
                       llvm::toString(hostJDExp.takeError());
        return false;
    }
    auto procGenExp = llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
        J->getDataLayout().getGlobalPrefix());
    if (!procGenExp) {
        g_jtmb.reset();
        g_last_error = "DynamicLibrarySearchGenerator::GetForCurrentProcess failed: " +
                       llvm::toString(procGenExp.takeError());
        return false;
    }
    hostJDExp->addGenerator(std::move(*procGenExp));

    g_custom_extern_dylib = &(*customJDExp);
    g_host_process_dylib = &(*hostJDExp);
    g_jit = std::move(J);
    return true;
}

static bool isAllowedIntrinsic(llvm::StringRef name) {
    static const char *const kAllowedExactOrPrefix[] = {
        "llvm.sadd.with.overflow.",
        "llvm.ssub.with.overflow.",
        "llvm.smul.with.overflow.",
        "llvm.uadd.with.overflow.",
        "llvm.usub.with.overflow.",
        "llvm.expect.",
        "llvm.assume",
        "llvm.experimental.widenable.condition",
        "llvm.launder.invariant.group.",
        "llvm.strip.invariant.group.",
        "llvm.fabs.",
        "llvm.sqrt.",
        "llvm.fma.",
        "llvm.fmuladd.",
        "llvm.minnum.",
        "llvm.maxnum.",
        "llvm.minimum.",
        "llvm.maximum.",
        "llvm.fptosi.sat.",
        "llvm.fptoui.sat.",
        "llvm.sin.",
        "llvm.cos.",
        "llvm.tan.",
        "llvm.asin.",
        "llvm.acos.",
        "llvm.atan.",
        "llvm.atan2.",
        "llvm.sinh.",
        "llvm.cosh.",
        "llvm.tanh.",
        "llvm.exp.",
        "llvm.exp2.",
        "llvm.log.",
        "llvm.log10.",
        "llvm.log2.",
        "llvm.pow.",
        "llvm.ldexp.",
        "llvm.frexp.",
        "llvm.floor.",
        "llvm.ceil.",
        "llvm.trunc.",
        "llvm.rint.",
        "llvm.nearbyint.",
        "llvm.round.",
        "llvm.roundeven.",
        "llvm.copysign.",
        "llvm.is.fpclass.",
        "llvm.smin.",
        "llvm.smax.",
        "llvm.umin.",
        "llvm.umax.",
        "llvm.bswap.",
        "llvm.ctlz.",
        "llvm.cttz.",
        "llvm.ctpop.",
        "llvm.fshl.",
        "llvm.fshr.",
        "llvm.memcpy.",
        "llvm.memmove.",
        "llvm.memset.",
        "llvm.lifetime.start.",
        "llvm.lifetime.end.",
        "llvm.matrix.",
        "llvm.vector.reduce.",
        "llvm.dbg."
    };
    for (const char *pat : kAllowedExactOrPrefix) {
        llvm::StringRef pref(pat);
        if (pref.ends_with(".")) {
            if (name.starts_with(pref)) {
                return true;
            }
        } else {
            if (name == pref || name.starts_with(pref.str() + ".")) {
                return true;
            }
        }
    }
    return false;
}

static constexpr uint64_t kMaxGlobalAllocBytes = 64ULL * 1024ULL * 1024ULL;
static constexpr uint64_t kMaxFunctionAllocaBytes = 16ULL * 1024ULL * 1024ULL;

static bool isAllowedType(const llvm::Type *ty,
                          std::unordered_set<const llvm::Type *> &visited,
                          std::string &errOut) {
    if (!ty) {
        return true;
    }
    if (ty->isVoidTy() || ty->isLabelTy() || ty->isMetadataTy() || ty->isTokenTy()) {
        return true;
    }
    if (ty->isFloatTy() || ty->isDoubleTy() || ty->isPointerTy()) {
        return true;
    }
    if (auto *intTy = llvm::dyn_cast<llvm::IntegerType>(ty)) {
        unsigned bw = intTy->getBitWidth();
        if (bw == 1 || bw == 8 || bw == 16 || bw == 32 || bw == 64 || bw == 128) {
            return true;
        }
        errOut = "unsupported integer bit width: i" + std::to_string(bw);
        return false;
    }
    if (auto *vecTy = llvm::dyn_cast<llvm::FixedVectorType>(ty)) {
        const llvm::Type *elem = vecTy->getElementType();
        if (!isAllowedType(elem, visited, errOut)) {
            return false;
        }
        uint64_t elemBits = elem->getPrimitiveSizeInBits().getFixedValue();
        if (elem->isPointerTy()) {
            elemBits = 64;
        }
        static constexpr uint64_t kMaxDefaultVecBits = 512ULL;
        uint64_t totalBits = elemBits * vecTy->getNumElements();
        if (elemBits == 0 || totalBits > kMaxDefaultVecBits) {
            errOut = "unsupported vector width (> " + std::to_string(kMaxDefaultVecBits) + " bits)";
            return false;
        }
        return true;
    }
    if (llvm::isa<llvm::ScalableVectorType>(ty)) {
        errOut = "scalable vector types are not supported";
        return false;
    }
    if (!visited.insert(ty).second) {
        return true;
    }
    if (auto *arrTy = llvm::dyn_cast<llvm::ArrayType>(ty)) {
        if (arrTy->getNumElements() > kMaxGlobalAllocBytes) {
            errOut = "array element count exceeds 64 MB allocation limit";
            return false;
        }
        return isAllowedType(arrTy->getElementType(), visited, errOut);
    }
    if (auto *stTy = llvm::dyn_cast<llvm::StructType>(ty)) {
        if (stTy->isOpaque()) {
            errOut = "opaque struct types are not supported";
            return false;
        }
        for (unsigned i = 0; i < stTy->getNumElements(); i++) {
            if (!isAllowedType(stTy->getElementType(i), visited, errOut)) {
                return false;
            }
        }
        return true;
    }
    if (auto *fnTy = llvm::dyn_cast<llvm::FunctionType>(ty)) {
        if (!isAllowedType(fnTy->getReturnType(), visited, errOut)) {
            return false;
        }
        for (const llvm::Type *paramTy : fnTy->params()) {
            if (!isAllowedType(paramTy, visited, errOut)) {
                return false;
            }
        }
        return true;
    }
    std::string tyStr;
    llvm::raw_string_ostream os(tyStr);
    ty->print(os);
    os.flush();
    errOut = "unsupported LLVM type: " + tyStr;
    return false;
}

static constexpr uint64_t kMaxMatrixDim = 16ULL;
static constexpr uint64_t kMaxMatrixElems = 256ULL;   /* 16 x 16 */
static constexpr uint64_t kMaxMatrixVecBits = 16384ULL; /* 256 x f64 */

static bool isMatrixIntrinsicID(llvm::Intrinsic::ID id) {
    return id == llvm::Intrinsic::matrix_transpose
        || id == llvm::Intrinsic::matrix_multiply
        || id == llvm::Intrinsic::matrix_column_major_load
        || id == llvm::Intrinsic::matrix_column_major_store;
}

/* True iff ty is a fixed float/double vector strictly > 512 bits and <= 16384 bits
 * (<= 256 elements, i.e., up to 16x16 float or double). Never matches integer,
 * i1 mask, pointer, scalable, struct, or array types. */
static bool isValidWideMatrixVectorType(const llvm::Type *ty) {
    auto *vecTy = llvm::dyn_cast_or_null<llvm::FixedVectorType>(ty);
    if (!vecTy) {
        return false;
    }
    const llvm::Type *elem = vecTy->getElementType();
    if (!elem || (!elem->isFloatTy() && !elem->isDoubleTy())) {
        return false;
    }
    uint64_t numElems = vecTy->getNumElements();
    if (numElems == 0ULL || numElems > kMaxMatrixElems) {
        return false;
    }
    uint64_t elemBits = elem->getPrimitiveSizeInBits().getFixedValue();
    uint64_t totalBits = elemBits * numElems;
    return totalBits > 512ULL && totalBits <= kMaxMatrixVecBits;
}

static bool extractMatrixDimArg(const llvm::CallBase &CB,
                                unsigned argIdx,
                                const char *dimLabel,
                                uint64_t &outDim,
                                std::string &errOut) {
    if (argIdx >= CB.arg_size()) {
        errOut = "malformed @llvm.matrix.* call (missing " + std::string(dimLabel) + " operand)";
        return false;
    }
    const llvm::Value *arg = CB.getArgOperand(argIdx);
    auto *ci = llvm::dyn_cast_or_null<llvm::ConstantInt>(arg);
    if (!ci || !ci->getType()->isIntegerTy(32)) {
        errOut = "@llvm.matrix.* dimension '" + std::string(dimLabel) +
                 "' must be a compile-time i32 constant";
        return false;
    }
    int64_t sval = ci->getSExtValue();
    if (sval < 1 || static_cast<uint64_t>(sval) > kMaxMatrixDim) {
        errOut = "@llvm.matrix.* dimension '" + std::string(dimLabel) + "'=" +
                 std::to_string(sval) + " out of allowed range 1..16";
        return false;
    }
    outDim = static_cast<uint64_t>(sval);
    return true;
}

static bool checkMatrixVecShape(const llvm::Type *ty,
                                uint64_t expectedElems,
                                const char *ctxLabel,
                                std::string &errOut) {
    auto *vecTy = llvm::dyn_cast_or_null<llvm::FixedVectorType>(ty);
    if (!vecTy) {
        errOut = std::string(ctxLabel) + " must be a fixed vector type";
        return false;
    }
    if (vecTy->getNumElements() != expectedElems) {
        errOut = std::string(ctxLabel) + " vector length (" +
                 std::to_string(vecTy->getNumElements()) +
                 ") does not match matrix dimensions (" +
                 std::to_string(expectedElems) + ")";
        return false;
    }
    if (expectedElems > kMaxMatrixElems) {
        errOut = std::string(ctxLabel) + " exceeds maximum 256 matrix elements";
        return false;
    }
    return true;
}

static bool validateMatrixIntrinsicCall(const llvm::CallBase &CB,
                                        const llvm::Function &callee,
                                        std::string &errOut) {
    llvm::Intrinsic::ID id = callee.getIntrinsicID();
    if (!isMatrixIntrinsicID(id)) {
        errOut = "unsupported matrix intrinsic: " + callee.getName().str();
        return false;
    }
    if (id == llvm::Intrinsic::matrix_transpose) {
        uint64_t rows = 0, cols = 0;
        if (CB.arg_size() != 3
         || !extractMatrixDimArg(CB, 1, "rows", rows, errOut)
         || !extractMatrixDimArg(CB, 2, "cols", cols, errOut)) {
            if (errOut.empty()) errOut = "malformed @llvm.matrix.transpose call";
            return false;
        }
        uint64_t rc = rows * cols;
        if (rc > kMaxMatrixElems) {
            errOut = "@llvm.matrix.transpose shape exceeds 256 elements";
            return false;
        }
        return checkMatrixVecShape(CB.getType(), rc, "@llvm.matrix.transpose result", errOut)
            && checkMatrixVecShape(CB.getArgOperand(0)->getType(), rc, "@llvm.matrix.transpose input", errOut);
    }
    if (id == llvm::Intrinsic::matrix_multiply) {
        uint64_t rows = 0, inner = 0, cols = 0;
        if (CB.arg_size() != 5
         || !extractMatrixDimArg(CB, 2, "rows", rows, errOut)
         || !extractMatrixDimArg(CB, 3, "inner", inner, errOut)
         || !extractMatrixDimArg(CB, 4, "cols", cols, errOut)) {
            if (errOut.empty()) errOut = "malformed @llvm.matrix.multiply call";
            return false;
        }
        uint64_t rc = rows * cols;
        uint64_t rk = rows * inner;
        uint64_t kc = inner * cols;
        if (rc > kMaxMatrixElems || rk > kMaxMatrixElems || kc > kMaxMatrixElems) {
            errOut = "@llvm.matrix.multiply shape exceeds 256 elements";
            return false;
        }
        return checkMatrixVecShape(CB.getType(), rc, "@llvm.matrix.multiply result", errOut)
            && checkMatrixVecShape(CB.getArgOperand(0)->getType(), rk, "@llvm.matrix.multiply lhs", errOut)
            && checkMatrixVecShape(CB.getArgOperand(1)->getType(), kc, "@llvm.matrix.multiply rhs", errOut);
    }
    if (id == llvm::Intrinsic::matrix_column_major_load) {
        uint64_t rows = 0, cols = 0;
        if (CB.arg_size() != 5
         || !extractMatrixDimArg(CB, 3, "rows", rows, errOut)
         || !extractMatrixDimArg(CB, 4, "cols", cols, errOut)) {
            if (errOut.empty()) errOut = "malformed @llvm.matrix.column.major.load call";
            return false;
        }
        uint64_t rc = rows * cols;
        if (rc > kMaxMatrixElems) {
            errOut = "@llvm.matrix.column.major.load shape exceeds 256 elements";
            return false;
        }
        return checkMatrixVecShape(CB.getType(), rc, "@llvm.matrix.column.major.load result", errOut);
    }
    if (id == llvm::Intrinsic::matrix_column_major_store) {
        uint64_t rows = 0, cols = 0;
        if (CB.arg_size() != 6
         || !extractMatrixDimArg(CB, 4, "rows", rows, errOut)
         || !extractMatrixDimArg(CB, 5, "cols", cols, errOut)) {
            if (errOut.empty()) errOut = "malformed @llvm.matrix.column.major.store call";
            return false;
        }
        uint64_t rc = rows * cols;
        if (rc > kMaxMatrixElems) {
            errOut = "@llvm.matrix.column.major.store shape exceeds 256 elements";
            return false;
        }
        return checkMatrixVecShape(CB.getArgOperand(0)->getType(), rc, "@llvm.matrix.column.major.store input", errOut);
    }
    return false;
}

static bool isZeroOrUndefWideVecConstant(const llvm::Value *v) {
    return v && (llvm::isa<llvm::UndefValue>(v)
              || llvm::isa<llvm::PoisonValue>(v)
              || llvm::isa<llvm::ConstantAggregateZero>(v));
}

static bool isAllowedWideMatrixInstruction(const llvm::Instruction &I,
                                           bool isMatrixIntrinsicCall,
                                           std::string &errOut) {
    if (isMatrixIntrinsicCall) {
        return true;
    }
    unsigned opc = I.getOpcode();
    if (opc == llvm::Instruction::FNeg
     || opc == llvm::Instruction::FAdd
     || opc == llvm::Instruction::FSub
     || opc == llvm::Instruction::FMul
     || opc == llvm::Instruction::FDiv) {
        if (!isValidWideMatrixVectorType(I.getType())) {
            errOut = "wide vector FP op requires float/double matrix vector <= 16384 bits (<= 256 lanes)";
            return false;
        }
        return true;
    }
    if (auto *IEI = llvm::dyn_cast<llvm::InsertElementInst>(&I)) {
        if (!isValidWideMatrixVectorType(IEI->getType())) {
            errOut = "wide insertelement requires float/double matrix vector <= 16384 bits (<= 256 lanes)";
            return false;
        }
        const llvm::Value *baseVec = IEI->getOperand(0);
        const llvm::Value *scalarVal = IEI->getOperand(1);
        auto *idxConst = llvm::dyn_cast<llvm::ConstantInt>(IEI->getOperand(2));
        if (!isZeroOrUndefWideVecConstant(baseVec)
         || (!scalarVal->getType()->isFloatTy() && !scalarVal->getType()->isDoubleTy())
         || !idxConst || !idxConst->isZero()) {
            errOut = "wide insertelement (> 512 bits) is only permitted for lane-0 float/double scalar splats";
            return false;
        }
        return true;
    }
    if (auto *SVI = llvm::dyn_cast<llvm::ShuffleVectorInst>(&I)) {
        if (!isValidWideMatrixVectorType(SVI->getType())
         || !isValidWideMatrixVectorType(SVI->getOperand(0)->getType())
         || !isZeroOrUndefWideVecConstant(SVI->getOperand(1))) {
            errOut = "wide shufflevector (> 512 bits) is only permitted for float/double scalar splats";
            return false;
        }
        for (int m : SVI->getShuffleMask()) {
            if (m != 0 && m != llvm::PoisonMaskElem) {
                errOut = "wide shufflevector (> 512 bits) mask must be a lane-0 scalar splat";
                return false;
            }
        }
        return true;
    }
    if (auto *PN = llvm::dyn_cast<llvm::PHINode>(&I)) {
        if (!isValidWideMatrixVectorType(PN->getType())) {
            errOut = "wide phi (> 512 bits) requires float/double matrix vector <= 16384 bits (<= 256 lanes)";
            return false;
        }
        return true;
    }
    if (auto *SI = llvm::dyn_cast<llvm::SelectInst>(&I)) {
        if (!SI->getCondition()->getType()->isIntegerTy(1)) {
            errOut = "wide select (> 512 bits) requires scalar i1 condition (vector i1 masks are forbidden)";
            return false;
        }
        if (!isValidWideMatrixVectorType(SI->getType())) {
            errOut = "wide select (> 512 bits) requires float/double matrix vector <= 16384 bits (<= 256 lanes)";
            return false;
        }
        return true;
    }
    errOut = std::string("wide vector (> 512 bits) is forbidden on '") +
             I.getOpcodeName() + "' instruction";
    return false;
}

static bool verifyWideMatrixDataflow(const llvm::Function &F,
                                     const std::vector<const llvm::Instruction *> &fnMatrixCalls,
                                     const std::unordered_set<const llvm::Instruction *> &fnWideInsts,
                                     std::string &errOut) {
    if (fnWideInsts.empty()) {
        return true;
    }
    if (fnMatrixCalls.empty()) {
        errOut = "wide vector (> 512 bits) used in function '" + F.getName().str() +
                 "' without @llvm.matrix.* calls";
        return false;
    }
    /* Forward reachability from @llvm.matrix.* calls across allowed wide SSA ops. */
    std::unordered_set<const llvm::Instruction *> fromMatrix;
    std::deque<const llvm::Instruction *> work;
    for (const llvm::Instruction *mc : fnMatrixCalls) {
        if (fnWideInsts.count(mc) && fromMatrix.insert(mc).second) {
            work.push_back(mc);
        }
    }
    while (!work.empty()) {
        const llvm::Instruction *cur = work.front();
        work.pop_front();
        for (const llvm::User *U : cur->users()) {
            if (auto *UI = llvm::dyn_cast<llvm::Instruction>(U)) {
                if (fnWideInsts.count(UI) && fromMatrix.insert(UI).second) {
                    work.push_back(UI);
                }
            }
        }
    }
    /* Backward reachability into @llvm.matrix.* calls and fromMatrix ops
     * (allows scalar splats, phis, selects, and FP ops feeding matrix math/stores). */
    std::unordered_set<const llvm::Instruction *> participating = fromMatrix;
    for (const llvm::Instruction *seed : participating) {
        work.push_back(seed);
    }
    while (!work.empty()) {
        const llvm::Instruction *cur = work.front();
        work.pop_front();
        for (const llvm::Value *op : cur->operands()) {
            if (auto *opI = llvm::dyn_cast_or_null<llvm::Instruction>(op)) {
                if (fnWideInsts.count(opI) && participating.insert(opI).second) {
                    work.push_back(opI);
                }
            }
        }
    }
    for (const llvm::Instruction *wi : fnWideInsts) {
        if (participating.count(wi) == 0) {
            errOut = std::string("wide vector (> 512 bits) instruction '") +
                     wi->getOpcodeName() +
                     "' does not participate in @llvm.matrix.* dataflow";
            return false;
        }
    }
    return true;
}

static bool isExactAotFnSignature(const llvm::FunctionType *ft) {
    if (!ft || ft->isVarArg()) {
        return false;
    }
    if (!ft->getReturnType()->isIntegerTy(64)) {
        return false;
    }
    if (ft->getNumParams() != 5) {
        return false;
    }
    return ft->getParamType(0)->isPointerTy()
        && ft->getParamType(1)->isPointerTy()
        && ft->getParamType(2)->isPointerTy()
        && ft->getParamType(3)->isIntegerTy(64)
        && ft->getParamType(4)->isIntegerTy(32);
}

static bool isExactE0FnSignature(const llvm::FunctionType *ft) {
    if (!ft || ft->isVarArg()) {
        return false;
    }
    if (!ft->getReturnType()->isIntegerTy(64)) {
        return false;
    }
    if (ft->getNumParams() != 6) {
        return false;
    }
    return ft->getParamType(0)->isPointerTy()
        && ft->getParamType(1)->isPointerTy()
        && ft->getParamType(2)->isPointerTy()
        && ft->getParamType(3)->isPointerTy()
        && ft->getParamType(4)->isIntegerTy(64)
        && ft->getParamType(5)->isIntegerTy(64);
}

static bool matchesHelperTy(const llvm::Type *ty, HelperArgTy expected) {
    if (!ty) {
        return false;
    }
    switch (expected) {
        case HelperArgTy::Void:   return ty->isVoidTy();
        case HelperArgTy::Ptr:    return ty->isPointerTy();
        case HelperArgTy::I8:     return ty->isIntegerTy(8);
        case HelperArgTy::I32:    return ty->isIntegerTy(32);
        case HelperArgTy::I64:    return ty->isIntegerTy(64);
        case HelperArgTy::Float:  return ty->isFloatTy();
        case HelperArgTy::Double: return ty->isDoubleTy();
    }
    return false;
}

enum class HelperCC : uint8_t {
    C       = 0,
    E0      = 1,
    AotCold = 2
};

struct AllowedHelperProto {
    const char *name;
    HelperCC ccKind;
    HelperArgTy ret;
    uint8_t numParams;
    HelperArgTy params[10];
};

static bool isAllowedExternalGlobal(llvm::StringRef name) {
    return name == "llvmir_aot_ksel"
        || name == "llvmir_aot_chunks"
        || name == "llvmir_aot_force_bail";
}

/* Note: ONLY the 7 AOT-only cold helpers use HelperCC::AotCold (preserve_mostcc
 * when the VM exports llvmir_aot_preserve_most_cold_helpers == 1). Helpers shared
 * with Pass 1/Pass 2 stencils MUST always keep HelperCC::C. */
static const AllowedHelperProto kAllowedHelperProtos[] = {
    { "llvmir_rt_aot_events",         HelperCC::AotCold, HelperArgTy::I32,    6, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I32 } },
    { "llvmir_rt_aot_send_miss",      HelperCC::AotCold, HelperArgTy::I32,    9, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I32, HelperArgTy::I32, HelperArgTy::I32 } },
    { "llvmir_rt_return",             HelperCC::C,       HelperArgTy::Void,   7, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I32 } },
    { "llvmir_rt_generic",            HelperCC::C,       HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_rt_overflow",           HelperCC::C,       HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_rt_arith_mixed",        HelperCC::C,       HelperArgTy::I32,    5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_rt_float_box",          HelperCC::C,       HelperArgTy::Void,   6, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Double } },
    { "llvmir_rt_marry_this_context", HelperCC::C,       HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_rt_marry_for_closure",  HelperCC::C,       HelperArgTy::Void,   6, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I32 } },
    { "llvmir_rt_context_ivar",       HelperCC::C,       HelperArgTy::Void,   6, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I32 } },
    { "llvmir_rt_aot_prim",           HelperCC::AotCold, HelperArgTy::I32,    7, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I32 } },
    { "llvmir_rt_exec_method",        HelperCC::C,       HelperArgTy::Void,   7, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I32 } },
    { "llvmir_rt_aot_tierup_jit",     HelperCC::AotCold, HelperArgTy::I32,    7, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I32 } },
    { "llvmir_aot_exec_e0",           HelperCC::E0,      HelperArgTy::I64,    6, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64 } },
    { "llvmir_aot_try_adopt_word_ci", HelperCC::AotCold, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I32 } },
    { "llvmir_aot_is_bitxor_sel",     HelperCC::AotCold, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_aot_verify_ksel",       HelperCC::AotCold, HelperArgTy::I32,    3, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I32 } },
    { "llvmir_aot_retired_stub",      HelperCC::C,       HelperArgTy::I64,    5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I32 } },
    { "memcpy",                       HelperCC::C,       HelperArgTy::Ptr,    3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "memmove",                      HelperCC::C,       HelperArgTy::Ptr,    3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "memset",                       HelperCC::C,       HelperArgTy::Ptr,    3, { HelperArgTy::Ptr, HelperArgTy::I32, HelperArgTy::I64 } },
#define LLVMORC_MATH_X(sym, c_fn_ty, ret_hty, nparams, ...) \
    { #sym, HelperCC::C, ret_hty, nparams, { __VA_ARGS__ } },
    LLVMORC_ALL_STATIC_C99_MATH()
#undef LLVMORC_MATH_X
#define LLVMORC_DLSYM_PROTO(sym_str, ret_hty, nparams, ...) \
    { sym_str, HelperCC::C, ret_hty, nparams, { __VA_ARGS__ } },
    LLVMORC_ALL_DLSYM_HELPERS(LLVMORC_DLSYM_PROTO)
#undef LLVMORC_DLSYM_PROTO
    /* Live-editable primitive VM helpers (ABI v3) */
    { "llvmir_prim_arg_count",        HelperCC::C,       HelperArgTy::I64,    0, {} },
    { "llvmir_prim_stack_value",      HelperCC::C,       HelperArgTy::I64,    1, { HelperArgTy::I64 } },
    { "llvmir_prim_pop_then_push",    HelperCC::C,       HelperArgTy::Void,   2, { HelperArgTy::I64, HelperArgTy::I64 } },
    { "llvmir_prim_fail_for",         HelperCC::C,       HelperArgTy::Void,   1, { HelperArgTy::I64 } },
    { "llvmir_prim_true_obj",         HelperCC::C,       HelperArgTy::I64,    0, {} },
    { "llvmir_prim_false_obj",        HelperCC::C,       HelperArgTy::I64,    0, {} },
    { "llvmir_prim_nil_obj",          HelperCC::C,       HelperArgTy::I64,    0, {} },
    { "llvmir_prim_bytes_data",       HelperCC::C,       HelperArgTy::Ptr,    2, { HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_prim_writable_bytes_data", HelperCC::C,    HelperArgTy::Ptr,    2, { HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_prim_words32_data",     HelperCC::C,       HelperArgTy::Ptr,    2, { HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_prim_words64_data",     HelperCC::C,       HelperArgTy::Ptr,    2, { HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_prim_extract_double",   HelperCC::C,       HelperArgTy::I32,    2, { HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_prim_box_double",       HelperCC::C,       HelperArgTy::I64,    1, { HelperArgTy::Double } },
    /* Leaf SIMD kernels (Stage 3 / Phase 3) */
    { "llvmir_simd_first_diff_u8",         HelperCC::C, HelperArgTy::I64,    3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_compare_bytes_collated",HelperCC::C, HelperArgTy::I64,    5, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_simd_bytes_equal",           HelperCC::C, HelperArgTy::I32,    3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_index_of_byte",         HelperCC::C, HelperArgTy::I64,    4, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I8 } },
    { "llvmir_simd_find_first_in_set",     HelperCC::C, HelperArgTy::I64,    4, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_simd_find_substring",        HelperCC::C, HelperArgTy::I64,    6, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_simd_copy_bytes_fwd",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_reverse_bytes",         HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_masked_copy_tail_u8",   HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_add_array",         HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_sub_array",         HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_mul_array",         HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_div_array",         HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_has_zero",          HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_add_scalar",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Double, HelperArgTy::I64 } },
    { "llvmir_simd_f32_sub_scalar",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Double, HelperArgTy::I64 } },
    { "llvmir_simd_f32_mul_scalar",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Double, HelperArgTy::I64 } },
    { "llvmir_simd_f32_equal",             HelperCC::C, HelperArgTy::I32,    3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_hash",              HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f32_dot",               HelperCC::C, HelperArgTy::Float,  3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f64_add_array",         HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f64_dot",               HelperCC::C, HelperArgTy::Double, 3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    /* Leaf @llvm.matrix.* matrix & GEMM kernels */
    { "llvmir_simd_mat2x2_mul_f32",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat2x2_mul_f64",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat3x3_mul_f32",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat3x3_mul_f64",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat4x4_mul_f32",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat4x4_mul_f64",        HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat4x4_transpose_f32",  HelperCC::C, HelperArgTy::Void,   2, { HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat4x4_transpose_f64",  HelperCC::C, HelperArgTy::Void,   2, { HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat4x4_vec_mul_f32",    HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat4x4_vec_mul_f64",    HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_mat_transpose_f32",     HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64 } },
    { "llvmir_simd_mat_transpose_f64",     HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64 } },
    { "llvmir_simd_gemm_f32",              HelperCC::C, HelperArgTy::Void,  10, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::Float, HelperArgTy::Float, HelperArgTy::I32, HelperArgTy::I32 } },
    { "llvmir_simd_gemm_f64",              HelperCC::C, HelperArgTy::Void,  10, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::Double, HelperArgTy::Double, HelperArgTy::I32, HelperArgTy::I32 } },
    /* Stage 3 BitBlt, Matrix2x3, LargeIntegers & SimdBulkVM leaf kernels */
    { "llvmir_simd_bitblt_fill_u32",       HelperCC::C, HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I32, HelperArgTy::I64, HelperArgTy::I64 } },
    { "llvmir_simd_bitblt_copy_u32",       HelperCC::C, HelperArgTy::Void,   8, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I32, HelperArgTy::I32 } },
    { "llvmir_simd_bitblt_blend34_u32",    HelperCC::C, HelperArgTy::Void,   6, { HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::I64, HelperArgTy::I64 } },
    { "llvmir_simd_m23_transform_point",   HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Double, HelperArgTy::Double } },
    { "llvmir_simd_m23_transform_rect",    HelperCC::C, HelperArgTy::Void,   6, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Double, HelperArgTy::Double, HelperArgTy::Double, HelperArgTy::Double } },
    { "llvmir_simd_m23_compose",           HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_simd_li_cmp_u32",            HelperCC::C, HelperArgTy::I32,    3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_li_add_u32",            HelperCC::C, HelperArgTy::I32,    5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_li_sub_u32",            HelperCC::C, HelperArgTy::I32,    5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_li_mul_u32",            HelperCC::C, HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_li_bitand_u32",         HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr } },
    { "llvmir_simd_li_bitor_u32",          HelperCC::C, HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_li_bitxor_u32",         HelperCC::C, HelperArgTy::Void,   5, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_sum",               HelperCC::C, HelperArgTy::I64,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_min",               HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_max",               HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_axpy",              HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I32, HelperArgTy::I64 } },
    { "llvmir_simd_u32_bitand",            HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_bitor",             HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_bitxor",            HelperCC::C, HelperArgTy::Void,   3, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_ctpop",             HelperCC::C, HelperArgTy::I64,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_u32_hash",              HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_i32_sum",               HelperCC::C, HelperArgTy::I64,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_i32_min",               HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_i32_max",               HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_i32_axpy",              HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I32, HelperArgTy::I64 } },
    { "llvmir_simd_f64_sum",               HelperCC::C, HelperArgTy::Double, 2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f64_min",               HelperCC::C, HelperArgTy::Double, 2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f64_max",               HelperCC::C, HelperArgTy::Double, 2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_simd_f64_axpy",              HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Double, HelperArgTy::I64 } },
    { "llvmir_simd_f64_hash",              HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    /* ORC-compiled UnifiedFFI callout runtime helpers */
    { "llvmir_ffi_enter",                  HelperCC::C, HelperArgTy::Void,   4, { HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_ffi_after_call_ok",          HelperCC::C, HelperArgTy::I32,    2, { HelperArgTy::Ptr, HelperArgTy::Ptr } },
    { "llvmir_ffi_complete_return",        HelperCC::C, HelperArgTy::Void,   2, { HelperArgTy::Ptr, HelperArgTy::I64 } },
    { "llvmir_ffi_current_receiver",       HelperCC::C, HelperArgTy::I64,    0, {} },
    { "llvmir_ffi_box_pointer",            HelperCC::C, HelperArgTy::I64,    1, { HelperArgTy::Ptr } },
    { "llvmir_ffi_box_double",             HelperCC::C, HelperArgTy::I64,    1, { HelperArgTy::Double } },
    { "llvmir_ffi_box_i64",                HelperCC::C, HelperArgTy::I64,    1, { HelperArgTy::I64 } },
    { "llvmir_ffi_box_u64",                HelperCC::C, HelperArgTy::I64,    1, { HelperArgTy::I64 } },
    { "llvmir_ffi_follow_fwd",             HelperCC::C, HelperArgTy::I64,    1, { HelperArgTy::I64 } }
};

static bool isUffiCAbiScalarOrPtrType(const llvm::Type *ty, bool allowVoid) {
    if (!ty) {
        return false;
    }
    if (allowVoid && ty->isVoidTy()) {
        return true;
    }
    if (ty->isPointerTy() || ty->isFloatTy() || ty->isDoubleTy()) {
        return true;
    }
    if (auto *intTy = llvm::dyn_cast<llvm::IntegerType>(ty)) {
        unsigned bw = intTy->getBitWidth();
        return bw == 8 || bw == 16 || bw == 32 || bw == 64;
    }
    return false;
}

static bool hasForbiddenExternCAbiAttrs(const llvm::AttributeList &attrs,
                                        unsigned numParams) {
    static constexpr llvm::Attribute::AttrKind kForbiddenParamOrRetKinds[] = {
        llvm::Attribute::ByVal,
        llvm::Attribute::ByRef,
        llvm::Attribute::StructRet,
        llvm::Attribute::InAlloca,
        llvm::Attribute::Preallocated,
        llvm::Attribute::InReg,
        llvm::Attribute::Nest,
        llvm::Attribute::SwiftSelf,
        llvm::Attribute::SwiftError,
        llvm::Attribute::SwiftAsync,
        llvm::Attribute::NoExt
    };
    static constexpr llvm::Attribute::AttrKind kForbiddenFnKinds[] = {
        llvm::Attribute::Naked,
        llvm::Attribute::ReturnsTwice,
        llvm::Attribute::PresplitCoroutine
    };
    for (llvm::Attribute::AttrKind kind : kForbiddenFnKinds) {
        if (attrs.hasFnAttr(kind)) {
            return true;
        }
    }
    if (attrs.hasFnAttr("target-cpu")
     || attrs.hasFnAttr("target-features")
     || attrs.hasFnAttr("tune-cpu")) {
        return true;
    }
    for (llvm::Attribute::AttrKind kind : kForbiddenParamOrRetKinds) {
        if (attrs.hasRetAttr(kind)) {
            return true;
        }
        for (unsigned i = 0; i < numParams; ++i) {
            if (attrs.hasParamAttr(i, kind)) {
                return true;
            }
        }
    }
    return false;
}

static bool isValidUffiIndirectCall(const llvm::CallBase &CB) {
    if (CB.getCallingConv() != llvm::CallingConv::C || CB.isMustTailCall()) {
        return false;
    }
    if (hasForbiddenExternCAbiAttrs(CB.getAttributes(), CB.arg_size())) {
        return false;
    }
    const llvm::FunctionType *ft = CB.getFunctionType();
    if (!ft || ft->isVarArg() || ft->getNumParams() > 16U) {
        return false;
    }
    if (!isUffiCAbiScalarOrPtrType(ft->getReturnType(), /*allowVoid=*/true)) {
        return false;
    }
    for (const llvm::Type *pt : ft->params()) {
        if (!isUffiCAbiScalarOrPtrType(pt, /*allowVoid=*/false)) {
            return false;
        }
    }
    return true;
}

static bool extractUffiMetadata(const llvm::Module &M,
                                const std::unordered_set<std::string> &allowedExternSyms,
                                bool &outIsUffi,
                                std::string &errOut) {
    outIsUffi = false;
    const llvm::NamedMDNode *umd = M.getNamedMetadata("llvmir.orc.uffi");
    if (!umd) {
        return true;
    }
    if (umd->getNumOperands() != 1U) {
        errOut = "!llvmir.orc.uffi must have exactly 1 operand node";
        return false;
    }
    const llvm::MDNode *node = umd->getOperand(0);
    if (!node || node->getNumOperands() != 1U) {
        errOut = "!llvmir.orc.uffi node must have exactly 1 operand (i32 1)";
        return false;
    }
    auto *cmd = llvm::dyn_cast_or_null<llvm::ConstantAsMetadata>(node->getOperand(0).get());
    auto *ci = cmd ? llvm::dyn_cast<llvm::ConstantInt>(cmd->getValue()) : nullptr;
    if (!ci || ci->getBitWidth() != 32U || ci->getZExtValue() != 1ULL) {
        errOut = "!llvmir.orc.uffi operand must be i32 1";
        return false;
    }
    if (!M.getNamedMetadata("llvmir.aot.entries") && !M.getNamedMetadata("llvmir.aot.key")) {
        errOut = "!llvmir.orc.uffi is only permitted on AOT method entry modules";
        return false;
    }
    if (allowedExternSyms.count("llvmir_ffi_enter") == 0) {
        errOut = "!llvmir.orc.uffi requires host VM exporting llvmir_ffi_enter";
        return false;
    }
    outIsUffi = true;
    return true;
}

static bool hasVmInterfaceSymbol(const char *symName) {
    if (!g_vm_iface || !g_vm_iface->symbols || !symName) {
        return false;
    }
    for (uint32_t i = 0; i < g_vm_iface->num_symbols; i++) {
        if (g_vm_iface->symbols[i].name && std::strcmp(g_vm_iface->symbols[i].name, symName) == 0) {
            return g_vm_iface->symbols[i].addr != nullptr;
        }
    }
    return false;
}

static bool isKnownAllowedHelperProto(llvm::StringRef name) {
    for (const AllowedHelperProto &p : kAllowedHelperProtos) {
        if (name == p.name) {
            return true;
        }
    }
    return false;
}

static bool isProtectedBuiltinExternSymbol(llvm::StringRef name) {
    return name.starts_with("llvmir_") || isKnownAllowedHelperProto(name);
}

static bool verifyAllowedHelperPrototype(const llvm::Function &F,
                                         llvm::CallingConv::ID e0CC,
                                         bool preserveMostColdHelpers,
                                         std::string &errOut) {
    llvm::StringRef name = F.getName();
    for (const AllowedHelperProto &p : kAllowedHelperProtos) {
        if (name != p.name) {
            continue;
        }
        llvm::CallingConv::ID expectedCC = llvm::CallingConv::C;
        if (p.ccKind == HelperCC::E0) {
            expectedCC = e0CC;
        } else if (p.ccKind == HelperCC::AotCold) {
            expectedCC = preserveMostColdHelpers
                ? llvm::CallingConv::PreserveMost
                : llvm::CallingConv::C;
        }
        if (F.getCallingConv() != expectedCC) {
            const char *expectedName =
                (expectedCC == llvm::CallingConv::PreserveMost) ? "preserve_mostcc"
                : ((expectedCC == llvm::CallingConv::C) ? "ccc" : "e0cc");
            errOut = "external helper '" + name.str()
                   + "' has invalid calling convention (expected " + expectedName + ")";
            return false;
        }
        const llvm::FunctionType *ft = F.getFunctionType();
        if (!ft || ft->isVarArg()
         || !matchesHelperTy(ft->getReturnType(), p.ret)
         || ft->getNumParams() != p.numParams) {
            errOut = "external helper '" + name.str() + "' has mismatched prototype";
            return false;
        }
        for (unsigned i = 0; i < p.numParams; i++) {
            if (!matchesHelperTy(ft->getParamType(i), p.params[i])) {
                errOut = "external helper '" + name.str() + "' has mismatched parameter " +
                         std::to_string(i) + " type";
                return false;
            }
        }
        if (hasForbiddenExternCAbiAttrs(F.getAttributes(), p.numParams)) {
            errOut = "external helper '" + name.str() + "' has forbidden ABI-altering attribute";
            return false;
        }
        return true;
    }

    errOut = "external symbol '" + name.str() + "' is not a callable allowed helper";
    return false;
}

static bool validateSymbolNameCharacters(llvm::StringRef name,
                                         const char *kindLabel,
                                         std::string &errOut) {
    if (name.empty()) {
        errOut = std::string(kindLabel) + " name must not be empty";
        return false;
    }
    for (char c : name) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20U || uc == 0x7FU) {
            errOut = std::string(kindLabel) + " name contains forbidden control character";
            return false;
        }
    }
    return true;
}

static bool validateExternCDeclaration(const llvm::Function &F, std::string &errOut) {
    if (F.getCallingConv() != llvm::CallingConv::C) {
        errOut = "extern_c declaration '" + F.getName().str() + "' must use C calling convention";
        return false;
    }
    const llvm::FunctionType *ft = F.getFunctionType();
    if (!ft) {
        errOut = "extern_c declaration '" + F.getName().str() + "' missing function type";
        return false;
    }
    const llvm::Type *retTy = ft->getReturnType();
    if (!isUffiCAbiScalarOrPtrType(retTy, /*allowVoid=*/true)) {
        errOut = "extern_c declaration '" + F.getName().str() + "' has unsupported C-ABI return type";
        return false;
    }
    for (unsigned i = 0; i < ft->getNumParams(); ++i) {
        if (!isUffiCAbiScalarOrPtrType(ft->getParamType(i), /*allowVoid=*/false)) {
            errOut = "extern_c declaration '" + F.getName().str() +
                     "' has unsupported C-ABI parameter " + std::to_string(i) + " type";
            return false;
        }
    }
    const llvm::AttributeList &attrs = F.getAttributes();
    if (hasForbiddenExternCAbiAttrs(attrs, ft->getNumParams())) {
        errOut = "extern_c declaration '" + F.getName().str() +
                 "' has forbidden ABI-altering attribute";
        return false;
    }
    if ((retTy->isIntegerTy(8) || retTy->isIntegerTy(16))
     && !attrs.hasRetAttr(llvm::Attribute::SExt)
     && !attrs.hasRetAttr(llvm::Attribute::ZExt)) {
        errOut = "extern_c declaration '" + F.getName().str() +
                 "' with i8/i16 return type requires signext or zeroext";
        return false;
    }
    for (unsigned i = 0; i < ft->getNumParams(); ++i) {
        const llvm::Type *pt = ft->getParamType(i);
        if ((pt->isIntegerTy(8) || pt->isIntegerTy(16))
         && !attrs.hasParamAttr(i, llvm::Attribute::SExt)
         && !attrs.hasParamAttr(i, llvm::Attribute::ZExt)) {
            errOut = "extern_c declaration '" + F.getName().str() +
                     "' parameter " + std::to_string(i) +
                     " of type i8/i16 requires signext or zeroext";
            return false;
        }
    }
    return true;
}

static bool validateExternCCallSite(const llvm::CallBase &CB,
                                    const llvm::Function &callee,
                                    std::string &errOut) {
    if (CB.isMustTailCall()) {
        errOut = "musttail call to extern_c declaration '" + callee.getName().str() + "' is forbidden";
        return false;
    }
    if (hasForbiddenExternCAbiAttrs(CB.getAttributes(), CB.arg_size())) {
        errOut = "call to extern_c declaration '" + callee.getName().str() +
                 "' has forbidden ABI-altering attribute";
        return false;
    }
    const llvm::FunctionType *ft = callee.getFunctionType();
    const llvm::AttributeList &fnAttrs = callee.getAttributes();
    const llvm::AttributeList &cbAttrs = CB.getAttributes();
    if (ft) {
        const llvm::Type *retTy = ft->getReturnType();
        if (retTy->isIntegerTy(8) || retTy->isIntegerTy(16)) {
            if (!cbAttrs.hasRetAttr(llvm::Attribute::SExt)
             && !cbAttrs.hasRetAttr(llvm::Attribute::ZExt)) {
                errOut = "call to extern_c declaration '" + callee.getName().str() +
                         "' with i8/i16 return type requires signext or zeroext at call site";
                return false;
            }
            if (cbAttrs.hasRetAttr(llvm::Attribute::SExt) != fnAttrs.hasRetAttr(llvm::Attribute::SExt)
             || cbAttrs.hasRetAttr(llvm::Attribute::ZExt) != fnAttrs.hasRetAttr(llvm::Attribute::ZExt)) {
                errOut = "call to extern_c declaration '" + callee.getName().str() +
                         "' has mismatched i8/i16 return extension attribute";
                return false;
            }
        }
        for (unsigned i = 0; i < ft->getNumParams() && i < CB.arg_size(); ++i) {
            const llvm::Type *pt = ft->getParamType(i);
            if (pt->isIntegerTy(8) || pt->isIntegerTy(16)) {
                if (!cbAttrs.hasParamAttr(i, llvm::Attribute::SExt)
                 && !cbAttrs.hasParamAttr(i, llvm::Attribute::ZExt)) {
                    errOut = "call to extern_c declaration '" + callee.getName().str() +
                             "' argument " + std::to_string(i) +
                             " of type i8/i16 requires signext or zeroext at call site";
                    return false;
                }
                if (cbAttrs.hasParamAttr(i, llvm::Attribute::SExt) != fnAttrs.hasParamAttr(i, llvm::Attribute::SExt)
                 || cbAttrs.hasParamAttr(i, llvm::Attribute::ZExt) != fnAttrs.hasParamAttr(i, llvm::Attribute::ZExt)) {
                    errOut = "call to extern_c declaration '" + callee.getName().str() +
                             "' argument " + std::to_string(i) +
                             " has mismatched i8/i16 extension attribute";
                    return false;
                }
            }
        }
    }
    if (ft && ft->isVarArg()) {
        for (unsigned argIdx = ft->getNumParams(); argIdx < CB.arg_size(); ++argIdx) {
            const llvm::Type *opTy = CB.getArgOperand(argIdx)->getType();
            if (!isUffiCAbiScalarOrPtrType(opTy, /*allowVoid=*/false)
             || opTy->isFloatTy()
             || opTy->isIntegerTy(8)
             || opTy->isIntegerTy(16)) {
                errOut = "variadic call to '" + callee.getName().str() +
                         "' argument " + std::to_string(argIdx) +
                         " must be a C default-promoted scalar or pointer (i32, i64, double, or ptr)";
                return false;
            }
        }
    }
    return true;
}

static bool extractExternCMetadata(const llvm::Module &M,
                                   bool allowExternC,
                                   bool &outIsExternC,
                                   std::string &errOut) {
    outIsExternC = false;
    const llvm::NamedMDNode *ecmd = M.getNamedMetadata("llvmir.orc.extern_c");
    if (!ecmd) {
        return true;
    }
    if (!allowExternC) {
        errOut = "!llvmir.orc.extern_c is only permitted on primitive units";
        return false;
    }
    if (ecmd->getNumOperands() != 1U) {
        errOut = "!llvmir.orc.extern_c must have exactly 1 operand node";
        return false;
    }
    const llvm::MDNode *node = ecmd->getOperand(0);
    if (!node || node->getNumOperands() != 1U) {
        errOut = "!llvmir.orc.extern_c node must have exactly 1 operand (i32 1)";
        return false;
    }
    auto *cmd = llvm::dyn_cast_or_null<llvm::ConstantAsMetadata>(node->getOperand(0).get());
    auto *ci = cmd ? llvm::dyn_cast<llvm::ConstantInt>(cmd->getValue()) : nullptr;
    if (!ci || ci->getBitWidth() != 32U || ci->getZExtValue() != 1ULL) {
        errOut = "!llvmir.orc.extern_c operand must be i32 1";
        return false;
    }
    outIsExternC = true;
    return true;
}

static bool exceedsRecursiveAllocCap(const llvm::Type *ty,
                                     const llvm::DataLayout &DL,
                                     uint64_t capBytes) {
    if (!ty || !ty->isSized()) {
        return true;
    }
    if (auto *arrTy = llvm::dyn_cast<llvm::ArrayType>(ty)) {
        uint64_t n = arrTy->getNumElements();
        if (n > capBytes) {
            return true;
        }
        const llvm::Type *elem = arrTy->getElementType();
        if (exceedsRecursiveAllocCap(elem, DL, capBytes)) {
            return true;
        }
        uint64_t elemBytes = DL.getTypeAllocSize(const_cast<llvm::Type *>(elem)).getFixedValue();
        if (elemBytes > 0 && n > capBytes / elemBytes) {
            return true;
        }
        return false;
    }
    if (auto *stTy = llvm::dyn_cast<llvm::StructType>(ty)) {
        if (stTy->isOpaque()) {
            return true;
        }
        uint64_t sum = 0;
        for (unsigned i = 0; i < stTy->getNumElements(); ++i) {
            const llvm::Type *et = stTy->getElementType(i);
            if (exceedsRecursiveAllocCap(et, DL, capBytes)) {
                return true;
            }
            uint64_t eb = DL.getTypeAllocSize(const_cast<llvm::Type *>(et)).getFixedValue();
            if (eb > capBytes || sum > capBytes - eb) {
                return true;
            }
            sum += eb;
        }
        return false;
    }
    return false;
}

static bool validateBoundedAllocType(llvm::Type *ty,
                                     const llvm::DataLayout &hostDL,
                                     const llvm::DataLayout &modDL,
                                     uint64_t maxBytes,
                                     const char *kindLabel,
                                     uint64_t &outBytes,
                                     std::string &errOut) {
    if (!ty || !ty->isSized()) {
        errOut = std::string(kindLabel) + " has unsized type";
        return false;
    }
    if (exceedsRecursiveAllocCap(ty, hostDL, maxBytes)
     || exceedsRecursiveAllocCap(ty, modDL, maxBytes)) {
        errOut = std::string(kindLabel) + " exceeds maximum allocation size limit";
        return false;
    }
    uint64_t hostBytes = hostDL.getTypeAllocSize(ty).getFixedValue();
    uint64_t modBytes = modDL.getTypeAllocSize(ty).getFixedValue();
    uint64_t bytes = std::max(hostBytes, modBytes);
    if (bytes > maxBytes) {
        errOut = std::string(kindLabel) + " allocation size (" +
                 std::to_string(bytes) + " bytes) exceeds limit";
        return false;
    }
    outBytes = bytes;
    return true;
}

static bool validateFunctionTargetAndGCAttributes(const llvm::Function &F,
                                                  std::string &errOut) {
    if (F.hasGC()) {
        errOut = "function GC strategy is forbidden: " + F.getName().str();
        return false;
    }
    if (F.hasFnAttribute("target-cpu")) {
        errOut = "function attribute 'target-cpu' is forbidden: " + F.getName().str();
        return false;
    }
    if (F.hasFnAttribute("target-features")) {
        errOut = "function attribute 'target-features' is forbidden: " + F.getName().str();
        return false;
    }
    if (F.hasFnAttribute("tune-cpu")) {
        errOut = "function attribute 'tune-cpu' is forbidden: " + F.getName().str();
        return false;
    }
    return true;
}

static bool validateBoundedAllocaInst(const llvm::AllocaInst &AI,
                                      const llvm::Function &F,
                                      const llvm::BasicBlock &BB,
                                      const llvm::DataLayout &hostDL,
                                      const llvm::DataLayout &modDL,
                                      uint64_t &inOutFnAllocaBytes,
                                      std::string &errOut) {
    uint64_t elemBytes = 0;
    if (!validateBoundedAllocType(AI.getAllocatedType(), hostDL, modDL,
                                  kMaxFunctionAllocaBytes, "alloca",
                                  elemBytes, errOut)) {
        return false;
    }
    uint64_t allocBytes = elemBytes;
    if (AI.isArrayAllocation()) {
        auto *ci = llvm::dyn_cast<llvm::ConstantInt>(AI.getArraySize());
        if (!ci || ci->getBitWidth() > 64U || &BB != &F.getEntryBlock()) {
            errOut = "dynamic or non-entry array alloca is forbidden in function: " +
                     F.getName().str();
            return false;
        }
        uint64_t count = ci->getZExtValue();
        if (count > kMaxFunctionAllocaBytes
         || (elemBytes > 0 && count > kMaxFunctionAllocaBytes / elemBytes)) {
            errOut = "array alloca exceeds 16 MB stack allocation limit in function: " +
                     F.getName().str();
            return false;
        }
        allocBytes = elemBytes * count;
    }
    if (allocBytes > kMaxFunctionAllocaBytes - inOutFnAllocaBytes) {
        errOut = "cumulative alloca size exceeds 16 MB stack allocation limit in function: " +
                 F.getName().str();
        return false;
    }
    inOutFnAllocaBytes += allocBytes;
    return true;
}

static bool validateModuleSecurity(const llvm::Module &M,
                                   const llvm::DataLayout &hostDL,
                                   llvm::CallingConv::ID e0CC,
                                   bool preserveMostColdHelpers,
                                   const std::unordered_set<std::string> &allowedExternSyms,
                                   bool allowExternC,
                                   bool *outIsExternC,
                                   std::string &errOut) {
    if (outIsExternC) {
        *outIsExternC = false;
    }
    if (!M.getModuleInlineAsm().empty()) {
        errOut = "module inline assembly is forbidden";
        return false;
    }
    if (!M.ifuncs().empty()) {
        errOut = "GlobalIFunc is forbidden";
        return false;
    }
    if (!M.alias_empty()) {
        errOut = "GlobalAlias is forbidden";
        return false;
    }

    bool isExternC = false;
    if (!extractExternCMetadata(M, allowExternC, isExternC, errOut)) {
        return false;
    }
    if (outIsExternC) {
        *outIsExternC = isExternC;
    }

    bool isUffiModule = false;
    if (!extractUffiMetadata(M, allowedExternSyms, isUffiModule, errOut)) {
        return false;
    }

    const llvm::DataLayout &modDL = M.getDataLayout();
    std::unordered_set<const llvm::Type *> visitedTypes;
    uint64_t totalGlobalBytes = 0;

    for (const llvm::GlobalVariable &GV : M.globals()) {
        llvm::StringRef name = GV.getName();
        const bool allowUnnamedLocal = !GV.isDeclaration() && GV.hasLocalLinkage();
        if (!(name.empty() && allowUnnamedLocal)
         && !validateSymbolNameCharacters(name, "global", errOut)) {
            return false;
        }
        if (name == "llvm.global_ctors" || name == "llvm.global_dtors") {
            errOut = "forbidden global: " + name.str();
            return false;
        }
        if (name.starts_with("__pharo_orc_")) {
            errOut = "reserved internal symbol prefix '__pharo_orc_': " + name.str();
            return false;
        }
        if (GV.isThreadLocal()) {
            errOut = "thread-local global is forbidden: " + name.str();
            return false;
        }
        if (GV.hasSection()) {
            errOut = "global variable with explicit section is forbidden: " + name.str();
            return false;
        }
        if (GV.isDeclaration()) {
            if (!GV.hasExternalLinkage()) {
                errOut = "external global declaration must have external linkage: " + name.str();
                return false;
            }
            if (allowedExternSyms.count(name.str()) == 0
             || !isAllowedExternalGlobal(name)) {
                errOut = "forbidden external global declaration: " + name.str();
                return false;
            }
        }
        if (!isAllowedType(GV.getValueType(), visitedTypes, errOut)) {
            return false;
        }
        uint64_t gvBytes = 0;
        if (!validateBoundedAllocType(GV.getValueType(), hostDL, modDL,
                                      kMaxGlobalAllocBytes, "global variable",
                                      gvBytes, errOut)) {
            return false;
        }
        if (gvBytes > kMaxGlobalAllocBytes - totalGlobalBytes) {
            errOut = "cumulative module global allocation size exceeds 64 MB limit";
            return false;
        }
        totalGlobalBytes += gvBytes;
    }

    for (const llvm::Function &F : M) {
        if (!validateSymbolNameCharacters(F.getName(), "function", errOut)) {
            return false;
        }
        if (F.getName().starts_with("__pharo_orc_")) {
            errOut = "reserved internal symbol prefix '__pharo_orc_': " + F.getName().str();
            return false;
        }
        if (F.hasPrologueData()) {
            errOut = "function prologue data is forbidden: " + F.getName().str();
            return false;
        }
        if (F.hasPrefixData()) {
            errOut = "function prefix data is forbidden: " + F.getName().str();
            return false;
        }
        if (F.hasPersonalityFn()) {
            errOut = "function personality routine is forbidden: " + F.getName().str();
            return false;
        }
        if (F.hasSection()) {
            errOut = "function with explicit section is forbidden: " + F.getName().str();
            return false;
        }
        if (!validateFunctionTargetAndGCAttributes(F, errOut)) {
            return false;
        }
        if (F.isDeclaration()) {
            if (!F.hasExternalLinkage()) {
                errOut = "external function declaration must have external linkage: " + F.getName().str();
                return false;
            }
            if (F.isIntrinsic()) {
                if (!isAllowedIntrinsic(F.getName())) {
                    errOut = "forbidden intrinsic: " + F.getName().str();
                    return false;
                }
                if (F.getName().starts_with("llvm.matrix.")) {
                    if (!isMatrixIntrinsicID(F.getIntrinsicID())) {
                        errOut = "unsupported matrix intrinsic declaration: " + F.getName().str();
                        return false;
                    }
                    const llvm::FunctionType *mft = F.getFunctionType();
                    if (!isAllowedType(mft->getReturnType(), visitedTypes, errOut)
                     && !isValidWideMatrixVectorType(mft->getReturnType())) {
                        return false;
                    }
                    for (const llvm::Type *pt : mft->params()) {
                        if (!isAllowedType(pt, visitedTypes, errOut)
                         && !isValidWideMatrixVectorType(pt)) {
                            return false;
                        }
                    }
                } else if (!isAllowedType(F.getFunctionType(), visitedTypes, errOut)) {
                    return false;
                }
            } else {
                if (!isAllowedType(F.getFunctionType(), visitedTypes, errOut)) {
                    return false;
                }
                if (!isExternC || isProtectedBuiltinExternSymbol(F.getName())) {
                    if (allowedExternSyms.count(F.getName().str()) == 0) {
                        errOut = "forbidden external symbol: " + F.getName().str();
                        return false;
                    }
                    if (!verifyAllowedHelperPrototype(F, e0CC, preserveMostColdHelpers, errOut)) {
                        return false;
                    }
                } else {
                    if (!validateExternCDeclaration(F, errOut)) {
                        return false;
                    }
                }
            }
            continue;
        }
        if (!isAllowedType(F.getFunctionType(), visitedTypes, errOut)) {
            return false;
        }
        if (F.getName() == "llvmir_aot_exec_e0") {
            errOut = "llvmir_aot_exec_e0 must be an external declaration, not defined in module";
            return false;
        }

        std::vector<const llvm::Instruction *> fnMatrixCalls;
        std::unordered_set<const llvm::Instruction *> fnWideInsts;
        uint64_t fnAllocaBytes = 0;

        for (const llvm::BasicBlock &BB : F) {
            for (const llvm::Instruction &I : BB) {
                if (auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&I)) {
                    if (!isAllowedType(AI->getAllocatedType(), visitedTypes, errOut)) {
                        return false;
                    }
                    if (!validateBoundedAllocaInst(*AI, F, BB, hostDL, modDL,
                                                   fnAllocaBytes, errOut)) {
                        return false;
                    }
                }
                if (auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(&I)) {
                    if (!isAllowedType(GEP->getSourceElementType(), visitedTypes, errOut)) {
                        return false;
                    }
                }

                bool isMatrixCall = false;
                if (auto *CB = llvm::dyn_cast<llvm::CallBase>(&I)) {
                    const llvm::Value *calleeOp = CB->getCalledOperand();
                    if (!calleeOp || llvm::isa<llvm::InlineAsm>(calleeOp)) {
                        errOut = "inline assembly call is forbidden";
                        return false;
                    }
                    if (CB->getAttributes().hasFnAttr("target-cpu")
                     || CB->getAttributes().hasFnAttr("target-features")
                     || CB->getAttributes().hasFnAttr("tune-cpu")) {
                        errOut = "call site target-cpu/target-features attribute is forbidden";
                        return false;
                    }
                    const llvm::Value *stripped = calleeOp->stripPointerCasts();
                    if (const llvm::Function *callee = llvm::dyn_cast<llvm::Function>(stripped)) {
                        if (!callee->isIntrinsic()) {
                            if (CB->getFunctionType() != callee->getFunctionType()) {
                                errOut = "call to '" + callee->getName().str() +
                                         "' has mismatched function type at call site";
                                return false;
                            }
                            if (CB->getCallingConv() != callee->getCallingConv()) {
                                errOut = "call to '" + callee->getName().str() +
                                         "' has mismatched calling convention";
                                return false;
                            }
                            if (callee->isDeclaration()
                             && hasForbiddenExternCAbiAttrs(CB->getAttributes(), CB->arg_size())) {
                                errOut = "call to '" + callee->getName().str() +
                                         "' has forbidden ABI-altering attribute";
                                return false;
                            }
                            if (isExternC
                             && callee->isDeclaration()
                             && !isProtectedBuiltinExternSymbol(callee->getName())) {
                                if (!validateExternCCallSite(*CB, *callee, errOut)) {
                                    return false;
                                }
                            }
                        } else if (callee->getName().starts_with("llvm.matrix.")
                                || isMatrixIntrinsicID(callee->getIntrinsicID())) {
                            if (!validateMatrixIntrinsicCall(*CB, *callee, errOut)) {
                                return false;
                            }
                            isMatrixCall = true;
                            fnMatrixCalls.push_back(&I);
                        }
                    } else {
                        const llvm::FunctionType *cft = CB->getFunctionType();
                        bool okAot  = isExactAotFnSignature(cft)
                                   && CB->getCallingConv() == llvm::CallingConv::C;
                        bool okE0   = isExactE0FnSignature(cft)
                                   && CB->getCallingConv() == e0CC;
                        bool okUffi = isUffiModule && isValidUffiIndirectCall(*CB);
                        if (!okAot && !okE0 && !okUffi) {
                            errOut = "indirect call has unsupported signature or calling convention";
                            return false;
                        }
                    }
                }

                bool instUsesWideVec = false;
                if (!isAllowedType(I.getType(), visitedTypes, errOut)) {
                    if (!isValidWideMatrixVectorType(I.getType())) {
                        return false;
                    }
                    instUsesWideVec = true;
                }
                for (const llvm::Value *op : I.operands()) {
                    if (!op) continue;
                    if (!isAllowedType(op->getType(), visitedTypes, errOut)) {
                        if (!isValidWideMatrixVectorType(op->getType())) {
                            return false;
                        }
                        if (!llvm::isa<llvm::Instruction>(op)
                         && !(llvm::isa<llvm::Constant>(op) && !llvm::isa<llvm::GlobalValue>(op))) {
                            errOut = "wide matrix vector operand (> 512 bits) must be a matrix SSA instruction or vector constant";
                            return false;
                        }
                        instUsesWideVec = true;
                    }
                }
                if (instUsesWideVec) {
                    if (!isAllowedWideMatrixInstruction(I, isMatrixCall, errOut)) {
                        return false;
                    }
                    fnWideInsts.insert(&I);
                }
            }
        }

        if (!verifyWideMatrixDataflow(F, fnMatrixCalls, fnWideInsts, errOut)) {
            return false;
        }
    }
    return true;
}

static bool validateObjectModuleSecurity(const llvm::Module &M,
                                         const llvm::DataLayout &hostDL,
                                         std::string &errOut) {
    if (!M.getModuleInlineAsm().empty()) {
        errOut = "module inline assembly is forbidden";
        return false;
    }
    if (!M.ifuncs().empty()) {
        errOut = "GlobalIFunc is forbidden";
        return false;
    }
    if (!M.alias_empty()) {
        errOut = "GlobalAlias is forbidden";
        return false;
    }

    const llvm::DataLayout &modDL = M.getDataLayout();
    std::unordered_set<const llvm::Type *> visitedTypes;
    uint64_t totalGlobalBytes = 0;

    for (const llvm::GlobalVariable &GV : M.globals()) {
        llvm::StringRef name = GV.getName();
        const bool allowUnnamedLocal = !GV.isDeclaration() && GV.hasLocalLinkage();
        if (!(name.empty() && allowUnnamedLocal)
         && !validateSymbolNameCharacters(name, "global", errOut)) {
            return false;
        }
        if (name == "llvm.global_ctors" || name == "llvm.global_dtors") {
            errOut = "forbidden global: " + name.str();
            return false;
        }
        if (GV.isThreadLocal()) {
            errOut = "thread-local global is forbidden: " + name.str();
            return false;
        }
        if (GV.hasSection()) {
            errOut = "global variable with explicit section is forbidden: " + name.str();
            return false;
        }
        if (GV.isDeclaration() && !GV.hasExternalLinkage()) {
            errOut = "external global declaration must have external linkage: " + name.str();
            return false;
        }
        if (!isAllowedType(GV.getValueType(), visitedTypes, errOut)) {
            return false;
        }
        uint64_t gvBytes = 0;
        if (!validateBoundedAllocType(GV.getValueType(), hostDL, modDL,
                                      kMaxGlobalAllocBytes, "global variable",
                                      gvBytes, errOut)) {
            return false;
        }
        if (gvBytes > kMaxGlobalAllocBytes - totalGlobalBytes) {
            errOut = "cumulative module global allocation size exceeds 64 MB limit";
            return false;
        }
        totalGlobalBytes += gvBytes;
    }

    for (const llvm::Function &F : M) {
        if (!validateSymbolNameCharacters(F.getName(), "function", errOut)) {
            return false;
        }
        if (F.hasPrologueData()) {
            errOut = "function prologue data is forbidden: " + F.getName().str();
            return false;
        }
        if (F.hasPrefixData()) {
            errOut = "function prefix data is forbidden: " + F.getName().str();
            return false;
        }
        if (F.hasPersonalityFn()) {
            errOut = "function personality routine is forbidden: " + F.getName().str();
            return false;
        }
        if (F.hasSection()) {
            errOut = "function with explicit section is forbidden: " + F.getName().str();
            return false;
        }
        if (!validateFunctionTargetAndGCAttributes(F, errOut)) {
            return false;
        }
        const llvm::FunctionType *ft = F.getFunctionType();
        if (F.isDeclaration()) {
            if (!F.hasExternalLinkage()) {
                errOut = "external function declaration must have external linkage: " + F.getName().str();
                return false;
            }
            if (F.isIntrinsic()) {
                if (!isAllowedIntrinsic(F.getName())) {
                    errOut = "forbidden intrinsic: " + F.getName().str();
                    return false;
                }
                if (F.getName().starts_with("llvm.matrix.")) {
                    if (!isMatrixIntrinsicID(F.getIntrinsicID())) {
                        errOut = "unsupported matrix intrinsic declaration: " + F.getName().str();
                        return false;
                    }
                    if (!isAllowedType(ft->getReturnType(), visitedTypes, errOut)
                     && !isValidWideMatrixVectorType(ft->getReturnType())) {
                        return false;
                    }
                    for (const llvm::Type *pt : ft->params()) {
                        if (!isAllowedType(pt, visitedTypes, errOut)
                         && !isValidWideMatrixVectorType(pt)) {
                            return false;
                        }
                    }
                } else if (!isAllowedType(ft, visitedTypes, errOut)) {
                    return false;
                }
            } else {
                if (!isAllowedType(ft, visitedTypes, errOut)) {
                    return false;
                }
                if (hasForbiddenExternCAbiAttrs(F.getAttributes(), ft->getNumParams())) {
                    errOut = "external declaration '" + F.getName().str() +
                             "' has forbidden ABI-altering attribute";
                    return false;
                }
            }
            continue;
        }

        if (!isAllowedType(ft, visitedTypes, errOut)) {
            return false;
        }
        if (hasForbiddenExternCAbiAttrs(F.getAttributes(), ft->getNumParams())) {
            errOut = "function '" + F.getName().str() +
                     "' has forbidden ABI-altering attribute";
            return false;
        }

        std::vector<const llvm::Instruction *> fnMatrixCalls;
        std::unordered_set<const llvm::Instruction *> fnWideInsts;
        uint64_t fnAllocaBytes = 0;

        for (const llvm::BasicBlock &BB : F) {
            for (const llvm::Instruction &I : BB) {
                if (auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&I)) {
                    if (!isAllowedType(AI->getAllocatedType(), visitedTypes, errOut)) {
                        return false;
                    }
                    if (!validateBoundedAllocaInst(*AI, F, BB, hostDL, modDL,
                                                   fnAllocaBytes, errOut)) {
                        return false;
                    }
                }
                if (auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(&I)) {
                    if (!isAllowedType(GEP->getSourceElementType(), visitedTypes, errOut)) {
                        return false;
                    }
                }

                bool isMatrixCall = false;
                if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(&I)) {
                    const llvm::Value *calleeOp = CB->getCalledOperand();
                    if (CB->isInlineAsm() || !calleeOp || llvm::isa<llvm::InlineAsm>(calleeOp)) {
                        errOut = "inline assembly is forbidden";
                        return false;
                    }
                    if (hasForbiddenExternCAbiAttrs(CB->getAttributes(), CB->arg_size())) {
                        errOut = "call instruction has forbidden ABI-altering attribute";
                        return false;
                    }
                    const llvm::Value *stripped = calleeOp->stripPointerCasts();
                    const llvm::Function *callee = llvm::dyn_cast<llvm::Function>(stripped);
                    if (callee && callee->isIntrinsic()
                     && (callee->getName().starts_with("llvm.matrix.")
                      || isMatrixIntrinsicID(callee->getIntrinsicID()))) {
                        if (!validateMatrixIntrinsicCall(*CB, *callee, errOut)) {
                            return false;
                        }
                        isMatrixCall = true;
                        fnMatrixCalls.push_back(&I);
                    } else if (!isAllowedType(CB->getFunctionType(), visitedTypes, errOut)) {
                        return false;
                    }
                }

                bool instUsesWideVec = false;
                if (!isAllowedType(I.getType(), visitedTypes, errOut)) {
                    if (!isValidWideMatrixVectorType(I.getType())) {
                        return false;
                    }
                    instUsesWideVec = true;
                }
                for (const llvm::Use &U : I.operands()) {
                    const llvm::Value *op = U.get();
                    if (!op) continue;
                    if (llvm::isa<llvm::InlineAsm>(op)) {
                        errOut = "inline assembly is forbidden";
                        return false;
                    }
                    if (!isAllowedType(op->getType(), visitedTypes, errOut)) {
                        if (!isValidWideMatrixVectorType(op->getType())) {
                            return false;
                        }
                        if (!llvm::isa<llvm::Instruction>(op)
                         && !(llvm::isa<llvm::Constant>(op) && !llvm::isa<llvm::GlobalValue>(op))) {
                            errOut = "wide matrix vector operand (> 512 bits) must be a matrix SSA instruction or vector constant";
                            return false;
                        }
                        instUsesWideVec = true;
                    }
                }
                if (instUsesWideVec) {
                    if (!isAllowedWideMatrixInstruction(I, isMatrixCall, errOut)) {
                        return false;
                    }
                    fnWideInsts.insert(&I);
                }
            }
        }

        if (!verifyWideMatrixDataflow(F, fnMatrixCalls, fnWideInsts, errOut)) {
            return false;
        }
    }
    return true;
}

static bool extractMDString(const llvm::Metadata *md, std::string &out) {
    auto *mds = llvm::dyn_cast_or_null<llvm::MDString>(md);
    if (!mds) {
        return false;
    }
    out = mds->getString().str();
    return true;
}

static bool extractMDUInt32(const llvm::Metadata *md, uint32_t &out) {
    auto *cmd = llvm::dyn_cast_or_null<llvm::ConstantAsMetadata>(md);
    if (!cmd) {
        return false;
    }
    auto *ci = llvm::dyn_cast<llvm::ConstantInt>(cmd->getValue());
    if (!ci) {
        return false;
    }
    uint64_t val = ci->getZExtValue();
    if (val > 0xFFFFFFFFULL) {
        return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
}

static bool parseEntryMDNode(const llvm::MDNode *node,
                             const llvm::Module &M,
                             bool allowImplicitFn,
                             UnitEntry &outEntry,
                             std::string &errOut) {
    if (!node) {
        errOut = "null metadata entry node";
        return false;
    }
    unsigned nOps = node->getNumOperands();
    unsigned idx = 0;
    if (nOps == 4) {
        if (!extractMDString(node->getOperand(0).get(), outEntry.fn_name)) {
            errOut = "entry metadata operand 0 must be function name MDString";
            return false;
        }
        idx = 1;
    } else if (nOps == 3 && allowImplicitFn) {
        const llvm::Function *onlyFn = nullptr;
        size_t defCount = 0;
        for (const llvm::Function &F : M) {
            if (!F.isDeclaration()) {
                onlyFn = &F;
                defCount++;
            }
        }
        if (defCount != 1 || !onlyFn) {
            errOut = "3-operand !llvmir.aot.key requires exactly 1 defined function in module";
            return false;
        }
        outEntry.fn_name = onlyFn->getName().str();
        idx = 0;
    } else {
        errOut = "entry metadata node must have 4 operands (fn_name, header_oop_hex, hash_hex, bc_len)";
        return false;
    }

    std::string headerHex, hashHex;
    if (!extractMDString(node->getOperand(idx).get(), headerHex)
     || !parseHex64(headerHex, outEntry.header_oop)) {
        errOut = "invalid header_oop_hex in entry metadata";
        return false;
    }
    if (!extractMDString(node->getOperand(idx + 1).get(), hashHex)
     || !parseHex64(hashHex, outEntry.hash)) {
        errOut = "invalid hash_hex in entry metadata";
        return false;
    }
    if (!extractMDUInt32(node->getOperand(idx + 2).get(), outEntry.bc_len)) {
        errOut = "invalid bc_len in entry metadata";
        return false;
    }
    return true;
}

static bool extractEntriesMetadata(const llvm::Module &M,
                                   std::vector<UnitEntry> &entries,
                                   std::string &errOut) {
    entries.clear();
    if (const llvm::NamedMDNode *nmd = M.getNamedMetadata("llvmir.aot.entries")) {
        if (nmd->getNumOperands() == 0) {
            errOut = "!llvmir.aot.entries metadata is empty";
            return false;
        }
        for (unsigned i = 0; i < nmd->getNumOperands(); i++) {
            UnitEntry e;
            if (!parseEntryMDNode(nmd->getOperand(i), M, /*allowImplicitFn=*/false, e, errOut)) {
                return false;
            }
            entries.push_back(std::move(e));
        }
    } else if (const llvm::NamedMDNode *kmd = M.getNamedMetadata("llvmir.aot.key")) {
        if (kmd->getNumOperands() != 1) {
            errOut = "!llvmir.aot.key must have exactly 1 operand node";
            return false;
        }
        UnitEntry e;
        if (!parseEntryMDNode(kmd->getOperand(0), M, /*allowImplicitFn=*/true, e, errOut)) {
            return false;
        }
        entries.push_back(std::move(e));
    } else {
        errOut = "missing !llvmir.aot.entries (or !llvmir.aot.key) module metadata";
        return false;
    }

    for (const UnitEntry &e : entries) {
        const llvm::Function *F = M.getFunction(e.fn_name);
        if (!F || F->isDeclaration()) {
            errOut = "entry function not defined in module: " + e.fn_name;
            return false;
        }
        if (!isExactAotFnSignature(F->getFunctionType())) {
            errOut = "entry function '" + e.fn_name +
                     "' must have signature i64 (ptr, ptr, ptr, i64, i32)";
            return false;
        }
        if (F->getCallingConv() != llvm::CallingConv::C) {
            errOut = "AOT entry function must use C calling convention";
            return false;
        }
    }
    return true;
}

static bool extractSpeculativeMetadata(const llvm::Module &M,
                                       bool &outIsSpeculative,
                                       uint64_t &outSpecEpoch,
                                       std::string &errOut) {
    outIsSpeculative = false;
    outSpecEpoch = 0ULL;
    const llvm::NamedMDNode *smd = M.getNamedMetadata("llvmir.aot.speculative");
    if (!smd) {
        return true;
    }
    if (smd->getNumOperands() != 1) {
        errOut = "!llvmir.aot.speculative must have exactly 1 operand node";
        return false;
    }
    const llvm::MDNode *node = smd->getOperand(0);
    if (!node || node->getNumOperands() != 1) {
        errOut = "!llvmir.aot.speculative node must have exactly 1 operand (i64 compiledEpoch)";
        return false;
    }
    auto *cmd = llvm::dyn_cast_or_null<llvm::ConstantAsMetadata>(node->getOperand(0).get());
    if (!cmd) {
        errOut = "!llvmir.aot.speculative operand must be an i64 constant";
        return false;
    }
    auto *ci = llvm::dyn_cast<llvm::ConstantInt>(cmd->getValue());
    if (!ci || ci->getBitWidth() != 64) {
        errOut = "!llvmir.aot.speculative operand must be an i64 integer constant";
        return false;
    }
    outIsSpeculative = true;
    outSpecEpoch = ci->getZExtValue();
    return true;
}

/* =========================================================================
 * Persistent Disk ObjectCache (.orcobj Self-Framing Atomic Format)
 * ========================================================================= */

static bool isCacheDirDisabledToken(const char *s) {
    if (!s || !*s) {
        return true;
    }
    std::string low(s);
    for (char &c : low) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return low == "0" || low == "off" || low == "none" || low == "false" || low == "no";
}

static bool endsWithOrcObj(const char *name) {
    if (!name) return false;
    size_t len = std::strlen(name);
    return len > 7U && std::strcmp(name + (len - 7U), ".orcobj") == 0;
}

static bool isOrcObjTempFile(const char *name) {
    if (!name) return false;
    const char *p = std::strstr(name, ".orcobj.tmp.");
    return p != nullptr && p > name;
}

static bool verifyCacheDirSafe(const std::string &dir, std::string &errOut) {
    if (dir.empty()) {
        errOut = "empty cache directory path";
        return false;
    }
    struct stat st = {};
    if (lstat(dir.c_str(), &st) != 0) {
        errOut = "cache directory stat failed '" + dir + "': " + std::strerror(errno);
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        errOut = "cache directory path is not a directory (or is a symlink): " + dir;
        return false;
    }
    if (st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        errOut = "cache directory must be owned by current user and not group/world writable: " + dir;
        return false;
    }
    return true;
}

static bool ensureDirRecursive(const std::string &dirIn, std::string &errOut) {
    if (dirIn.empty()) {
        errOut = "empty cache directory path";
        return false;
    }
    std::string dir = dirIn;
    while (dir.size() > 1 && dir.back() == '/') {
        dir.pop_back();
    }
    struct stat st = {};
    if (lstat(dir.c_str(), &st) == 0) {
        /* Tighten user-owned directories created under default Linux umask 0002 (0775)
         * via fd-based fstat+fchmod (TOCTOU-safe), while still strictly rejecting
         * symlinks, foreign-owned directories, and world-writable (S_IWOTH) directories. */
        if (S_ISDIR(st.st_mode)
         && st.st_uid == geteuid()
         && (st.st_mode & S_IWOTH) == 0
         && (st.st_mode & S_IWGRP) != 0) {
            int dfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            if (dfd >= 0) {
                struct stat fst = {};
                if (fstat(dfd, &fst) == 0
                 && S_ISDIR(fst.st_mode)
                 && fst.st_uid == geteuid()
                 && (fst.st_mode & S_IWOTH) == 0
                 && (fst.st_mode & S_IWGRP) != 0) {
                    (void)fchmod(dfd, fst.st_mode & ~static_cast<mode_t>(S_IWGRP | S_IWOTH));
                }
                close(dfd);
            }
        }
        return verifyCacheDirSafe(dir, errOut);
    }
    std::string cur;
    size_t pos = 0;
    if (dir[0] == '/') {
        cur = "/";
        pos = 1;
    }
    while (pos <= dir.size()) {
        size_t slash = dir.find('/', pos);
        std::string comp = (slash == std::string::npos)
            ? dir.substr(pos)
            : dir.substr(pos, slash - pos);
        if (!comp.empty()) {
            if (!cur.empty() && cur.back() != '/') {
                cur.push_back('/');
            }
            cur += comp;
            if (mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) {
                errOut = "failed to create cache directory '" + cur + "': " + std::strerror(errno);
                return false;
            }
            if (stat(cur.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                errOut = "cache directory path component is not a directory: " + cur;
                return false;
            }
        }
        if (slash == std::string::npos) {
            break;
        }
        pos = slash + 1;
    }
    return verifyCacheDirSafe(dir, errOut);
}

static inline void appendU32LE(std::vector<uint8_t> &buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFU));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFU));
}

static inline void appendU64LE(std::vector<uint8_t> &buf, uint64_t v) {
    for (int i = 0; i < 8; i++) {
        buf.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFU));
    }
}

static inline bool readU32LE(const uint8_t *data, size_t size, size_t &pos, uint32_t &out) {
    if (pos + 4U > size) return false;
    out = static_cast<uint32_t>(data[pos])
        | (static_cast<uint32_t>(data[pos + 1]) << 8)
        | (static_cast<uint32_t>(data[pos + 2]) << 16)
        | (static_cast<uint32_t>(data[pos + 3]) << 24);
    pos += 4U;
    return true;
}

static inline bool readU64LE(const uint8_t *data, size_t size, size_t &pos, uint64_t &out) {
    if (pos + 8U > size) return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v |= static_cast<uint64_t>(data[pos + i]) << (8 * i);
    }
    pos += 8U;
    out = v;
    return true;
}

static void sha256UpdateU32LE(llvm::SHA256 &h, uint32_t v) {
    uint8_t b[4] = {
        static_cast<uint8_t>(v & 0xFFU),
        static_cast<uint8_t>((v >> 8) & 0xFFU),
        static_cast<uint8_t>((v >> 16) & 0xFFU),
        static_cast<uint8_t>((v >> 24) & 0xFFU)
    };
    h.update(llvm::ArrayRef<uint8_t>(b, 4));
}

static void sha256UpdateU64LE(llvm::SHA256 &h, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) {
        b[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFFU);
    }
    h.update(llvm::ArrayRef<uint8_t>(b, 8));
}

static void sha256UpdateFramed(llvm::SHA256 &h, llvm::StringRef s) {
    sha256UpdateU64LE(h, static_cast<uint64_t>(s.size()));
    h.update(s);
}

static std::string computeCacheKeyHex(const CompileEnvSnapshot &env,
                                      bool isBitcode,
                                      const std::string &unitName,
                                      int optLevel,
                                      const std::string &srcBytes) {
    llvm::SHA256 h;
    sha256UpdateFramed(h, "PHARO_ORCOBJ_V2");
    sha256UpdateU32LE(h, kOrcCachePolicyVersion);
    sha256UpdateFramed(h, LLVMORC_LLVM_VERSION);
    sha256UpdateFramed(h, env.host_triple);
    sha256UpdateFramed(h, env.host_cpu);
    sha256UpdateFramed(h, env.host_features_str);
    sha256UpdateU32LE(h, LLVMIR_ORC_ABI_VERSION);
    sha256UpdateU64LE(h, env.layout_hash);
    sha256UpdateU32LE(h, static_cast<uint32_t>(optLevel));
    const OrcPipelineMode effPipelineMode =
        (optLevel >= 2) ? env.pipeline_mode : OrcPipelineMode::Default;
    const bool effHotColdSplit =
        (optLevel >= 2 && effPipelineMode == OrcPipelineMode::Spur64)
            ? env.hot_cold_split
            : false;
    uint8_t flags[5] = {
        static_cast<uint8_t>(env.emit_e0 ? 1U : 0U),
        static_cast<uint8_t>(isBitcode ? 1U : 0U),
        static_cast<uint8_t>(effPipelineMode),
        static_cast<uint8_t>(effHotColdSplit ? 1U : 0U),
        static_cast<uint8_t>(env.preserve_most_cold_helpers ? 1U : 0U)
    };
    h.update(llvm::ArrayRef<uint8_t>(flags, 5));

    std::vector<std::string> sortedSyms(env.allowed_extern_syms.begin(),
                                        env.allowed_extern_syms.end());
    std::sort(sortedSyms.begin(), sortedSyms.end());
    sha256UpdateU32LE(h, static_cast<uint32_t>(sortedSyms.size()));
    for (const std::string &sym : sortedSyms) {
        sha256UpdateFramed(h, sym);
    }

    constexpr size_t kNumProtos =
        sizeof(kAllowedHelperProtos) / sizeof(kAllowedHelperProtos[0]);
    sha256UpdateU32LE(h, static_cast<uint32_t>(kNumProtos));
    for (const AllowedHelperProto &p : kAllowedHelperProtos) {
        sha256UpdateFramed(h, p.name);
        uint8_t protoMeta[3] = {
            static_cast<uint8_t>(p.ccKind),
            static_cast<uint8_t>(p.ret),
            p.numParams
        };
        h.update(llvm::ArrayRef<uint8_t>(protoMeta, 3));
        for (uint8_t i = 0; i < p.numParams; i++) {
            uint8_t paramTy = static_cast<uint8_t>(p.params[i]);
            h.update(llvm::ArrayRef<uint8_t>(&paramTy, 1));
        }
    }

    sha256UpdateFramed(h, unitName);
    sha256UpdateFramed(h, llvm::StringRef(srcBytes.data(), srcBytes.size()));

    std::array<uint8_t, 32> digest = h.final();
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.resize(64);
    for (size_t i = 0; i < 32; i++) {
        hex[2 * i]     = kHex[(digest[i] >> 4) & 0xFU];
        hex[2 * i + 1] = kHex[digest[i] & 0xFU];
    }
    return hex;
}

static bool readObjectCacheFile(const std::string &cacheDir,
                                const std::string &keyHex,
                                int expectedOptLevel,
                                bool expectedEmitE0,
                                std::vector<UnitEntry> &outEntries,
                                std::string &outObjBytes,
                                bool &outIsUffi) {
    std::string dirErr;
    if (!verifyCacheDirSafe(cacheDir, dirErr)) {
        return false;
    }

    std::string path = cacheDir + "/" + keyHex + ".orcobj";
    int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }

    struct stat st = {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()
     || st.st_size < static_cast<off_t>(kOrcObjHeaderSize)
     || static_cast<uint64_t>(st.st_size) > kMaxOrcObjFileSize) {
        close(fd);
        unlink(path.c_str());
        return false;
    }

    size_t fileSize = static_cast<size_t>(st.st_size);
    std::vector<uint8_t> buf(fileSize);
    size_t totalRead = 0;
    while (totalRead < fileSize) {
        ssize_t n = read(fd, buf.data() + totalRead, fileSize - totalRead);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) {
            close(fd);
            unlink(path.c_str());
            return false;
        }
        totalRead += static_cast<size_t>(n);
    }

    if (std::memcmp(buf.data(), kOrcObjMagic, 8) != 0) {
        close(fd);
        unlink(path.c_str());
        return false;
    }

    /* Verify full-file SHA-256 over all fields except the 32-byte digest itself:
     * [0..kOrcObjDigestOffset) (magic + abiVer + optLvl + numEntries + objSize)
     * plus [kOrcObjHeaderSize..fileSize) (serialized entries + raw object bytes). */
    std::array<uint8_t, 32> expectedSha = {};
    std::memcpy(expectedSha.data(), buf.data() + kOrcObjDigestOffset, 32U);
    {
        llvm::SHA256 sha;
        sha.update(llvm::ArrayRef<uint8_t>(buf.data(), kOrcObjDigestOffset));
        sha.update(llvm::ArrayRef<uint8_t>(buf.data() + kOrcObjHeaderSize,
                                           fileSize - kOrcObjHeaderSize));
        std::array<uint8_t, 32> actualSha = sha.final();
        if (actualSha != expectedSha) {
            close(fd);
            unlink(path.c_str());
            return false;
        }
    }

    size_t pos = 8U;
    uint32_t abiVer = 0, optLvl = 0, numEntries = 0;
    uint64_t objSize = 0;
    if (!readU32LE(buf.data(), fileSize, pos, abiVer)
     || !readU32LE(buf.data(), fileSize, pos, optLvl)
     || !readU32LE(buf.data(), fileSize, pos, numEntries)
     || !readU64LE(buf.data(), fileSize, pos, objSize)) {
        close(fd);
        unlink(path.c_str());
        return false;
    }
    if (abiVer != LLVMIR_ORC_ABI_VERSION
     || optLvl != static_cast<uint32_t>(expectedOptLevel)
     || numEntries == 0U || numEntries > 65536U
     || objSize == 0ULL || objSize > kMaxOrcObjFileSize) {
        close(fd);
        unlink(path.c_str());
        return false;
    }

    /* Skip verified 32-byte digest. */
    pos += 32U;

    const uint32_t expectedE0Flag = expectedEmitE0 ? 1U : 0U;
    bool seenUffi = false;
    std::vector<UnitEntry> parsedEntries;
    parsedEntries.reserve(numEntries);
    for (uint32_t i = 0; i < numEntries; i++) {
        uint32_t fnNameLen = 0;
        if (!readU32LE(buf.data(), fileSize, pos, fnNameLen)
         || fnNameLen == 0U || fnNameLen > 65536U
         || pos + fnNameLen > fileSize) {
            close(fd);
            unlink(path.c_str());
            return false;
        }
        UnitEntry e;
        e.fn_name.assign(reinterpret_cast<const char *>(buf.data() + pos), fnNameLen);
        pos += fnNameLen;

        uint32_t entryFlags = 0;
        if (!readU64LE(buf.data(), fileSize, pos, e.header_oop)
         || !readU64LE(buf.data(), fileSize, pos, e.hash)
         || !readU32LE(buf.data(), fileSize, pos, e.bc_len)
         || !readU32LE(buf.data(), fileSize, pos, entryFlags)) {
            close(fd);
            unlink(path.c_str());
            return false;
        }
        if ((entryFlags & ~2U) != expectedE0Flag) {
            close(fd);
            unlink(path.c_str());
            return false;
        }
        const bool entryIsUffi = ((entryFlags & 2U) != 0U);
        if (i == 0U) {
            seenUffi = entryIsUffi;
        } else if (entryIsUffi != seenUffi) {
            close(fd);
            unlink(path.c_str());
            return false;
        }
        parsedEntries.push_back(std::move(e));
    }

    if (fileSize - pos != static_cast<size_t>(objSize)) {
        close(fd);
        unlink(path.c_str());
        return false;
    }

    /* Best-effort mtime touch on the verified fd for LRU eviction ordering. */
    (void)futimens(fd, nullptr);
    close(fd);

    outEntries = std::move(parsedEntries);
    outObjBytes.assign(reinterpret_cast<const char *>(buf.data() + pos),
                       static_cast<size_t>(objSize));
    outIsUffi = seenUffi;
    return true;
}

static void enforceCacheSoftCap(const std::string &cacheDir,
                                uint64_t maxBytes,
                                const std::string &keepPath) {
    DIR *dp = opendir(cacheDir.c_str());
    if (!dp) {
        return;
    }
    struct CacheFileEntry {
        std::string path;
        uint64_t size = 0;
        time_t mtime = 0;
    };
    std::vector<CacheFileEntry> files;
    uint64_t totalBytes = 0;

    while (struct dirent *de = readdir(dp)) {
        if (!endsWithOrcObj(de->d_name)) {
            continue;
        }
        std::string full = cacheDir + "/" + de->d_name;
        struct stat st = {};
        if (lstat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            uint64_t sz = static_cast<uint64_t>(st.st_size);
            totalBytes += sz;
            files.push_back(CacheFileEntry{ std::move(full), sz, st.st_mtime });
        }
    }
    closedir(dp);

    if (totalBytes <= maxBytes) {
        return;
    }

    std::sort(files.begin(), files.end(),
              [](const CacheFileEntry &a, const CacheFileEntry &b) {
                  return a.mtime < b.mtime;
              });

    for (const CacheFileEntry &f : files) {
        if (totalBytes <= maxBytes) {
            break;
        }
        if (f.path == keepPath) {
            continue;
        }
        if (unlink(f.path.c_str()) == 0) {
            totalBytes = (totalBytes >= f.size) ? (totalBytes - f.size) : 0ULL;
        }
    }
}

static bool writeObjectCacheFileAtomic(const std::string &cacheDir,
                                       const std::string &keyHex,
                                       int optLevel,
                                       bool emitE0,
                                       bool isUffi,
                                       const std::vector<UnitEntry> &entries,
                                       const std::string &objBytes,
                                       uint64_t maxBytes) {
    if (cacheDir.empty() || keyHex.empty() || entries.empty() || objBytes.empty()) {
        return false;
    }
    std::string dirErr;
    if (!verifyCacheDirSafe(cacheDir, dirErr)) {
        return false;
    }

    std::vector<uint8_t> out;
    out.reserve(kOrcObjHeaderSize + entries.size() * 64U + objBytes.size());
    out.insert(out.end(), kOrcObjMagic, kOrcObjMagic + 8U);
    appendU32LE(out, LLVMIR_ORC_ABI_VERSION);
    appendU32LE(out, static_cast<uint32_t>(optLevel));
    appendU32LE(out, static_cast<uint32_t>(entries.size()));
    appendU64LE(out, static_cast<uint64_t>(objBytes.size()));
    /* Reserve 32-byte full-file SHA-256 slot at kOrcObjDigestOffset. */
    out.insert(out.end(), 32U, static_cast<uint8_t>(0));

    const uint32_t entryFlags = (emitE0 ? 1U : 0U) | (isUffi ? 2U : 0U);
    for (const UnitEntry &e : entries) {
        appendU32LE(out, static_cast<uint32_t>(e.fn_name.size()));
        out.insert(out.end(), e.fn_name.begin(), e.fn_name.end());
        appendU64LE(out, e.header_oop);
        appendU64LE(out, e.hash);
        appendU32LE(out, e.bc_len);
        appendU32LE(out, entryFlags);
    }
    out.insert(out.end(),
               reinterpret_cast<const uint8_t *>(objBytes.data()),
               reinterpret_cast<const uint8_t *>(objBytes.data()) + objBytes.size());

    {
        llvm::SHA256 sha;
        sha.update(llvm::ArrayRef<uint8_t>(out.data(), kOrcObjDigestOffset));
        sha.update(llvm::ArrayRef<uint8_t>(out.data() + kOrcObjHeaderSize,
                                           out.size() - kOrcObjHeaderSize));
        std::array<uint8_t, 32> fullSha = sha.final();
        std::memcpy(out.data() + kOrcObjDigestOffset, fullSha.data(), 32U);
    }

    uint64_t seq = g_cache_tmp_seq.fetch_add(1ULL, std::memory_order_relaxed);
    std::string finalPath = cacheDir + "/" + keyHex + ".orcobj";
    std::string tmpPath = finalPath + ".tmp." + std::to_string(static_cast<long long>(getpid()))
                        + "." + std::to_string(seq);

    int fd = open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }

    size_t written = 0;
    bool writeOk = true;
    while (written < out.size()) {
        ssize_t n = write(fd, out.data() + written, out.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            writeOk = false;
            break;
        }
        written += static_cast<size_t>(n);
    }
    if (close(fd) != 0) {
        writeOk = false;
    }
    if (!writeOk || rename(tmpPath.c_str(), finalPath.c_str()) != 0) {
        unlink(tmpPath.c_str());
        return false;
    }

    enforceCacheSoftCap(cacheDir, maxBytes, finalPath);
    return true;
}

static void scanCacheDirStats(const std::string &cacheDir,
                              uint64_t &outBytes,
                              uint64_t &outEntries) {
    outBytes = 0;
    outEntries = 0;
    if (cacheDir.empty()) {
        return;
    }
    DIR *dp = opendir(cacheDir.c_str());
    if (!dp) {
        return;
    }
    while (struct dirent *de = readdir(dp)) {
        if (!endsWithOrcObj(de->d_name)) {
            continue;
        }
        std::string full = cacheDir + "/" + de->d_name;
        struct stat st = {};
        if (lstat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            outBytes += static_cast<uint64_t>(st.st_size);
            outEntries++;
        }
    }
    closedir(dp);
}

static uint64_t clearCacheDirFiles(const std::string &cacheDir) {
    if (cacheDir.empty()) {
        return 0;
    }
    DIR *dp = opendir(cacheDir.c_str());
    if (!dp) {
        return 0;
    }
    std::vector<std::string> toRemove;
    while (struct dirent *de = readdir(dp)) {
        if (endsWithOrcObj(de->d_name) || isOrcObjTempFile(de->d_name)) {
            toRemove.push_back(cacheDir + "/" + de->d_name);
        }
    }
    closedir(dp);

    uint64_t removed = 0;
    for (const std::string &p : toRemove) {
        if (unlink(p.c_str()) == 0) {
            removed++;
        }
    }
    return removed;
}

/* =========================================================================
 * Shared Compilation Pipeline (Sync + Async + Persistent Disk ObjectCache)
 * ========================================================================= */

static CompileEnvSnapshot captureCompileEnv() {
    CompileEnvSnapshot env;
    env.target_triple = g_jit->getTargetTriple();
    env.data_layout = g_jit->getDataLayout();
    env.jtmb = g_jtmb;
    env.allowed_extern_syms = g_allowed_extern_syms;
    env.layout_hash = g_layout.layout_hash;
    env.emit_e0 = (g_layout.has_jit != 0U);
    env.verify_each = g_verify_each;
    env.pipeline_mode = static_cast<OrcPipelineMode>(
        g_pipeline_mode.load(std::memory_order_acquire));
    env.hot_cold_split = g_hot_cold_split.load(std::memory_order_acquire);
    env.preserve_most_cold_helpers = g_preserve_most_cold_helpers;
    env.host_triple = g_host_triple;
    env.host_cpu = g_host_cpu;
    env.host_features_str = g_host_features_str;
    {
        std::lock_guard<std::mutex> lk(g_cache_mutex);
        env.cache_enabled = g_cache_enabled && !g_cache_dir.empty();
        env.cache_dir = g_cache_dir;
        env.cache_max_bytes = g_cache_max_bytes;
    }
    return env;
}

/* Records the first error LLVM reports through a context. LLVM only prints such
 * errors ("error: ...") and then goes on with undefined values, so the object
 * emitted afterwards must never be installed or cached. */
struct CompileDiagnosticHandler final : public llvm::DiagnosticHandler {
    explicit CompileDiagnosticHandler(std::string &out) : first_error(out) {}

    bool handleDiagnostics(const llvm::DiagnosticInfo &DI) override {
        if (DI.getSeverity() != llvm::DS_Error) {
            return false;
        }
        if (first_error.empty()) {
            llvm::raw_string_ostream os(first_error);
            llvm::DiagnosticPrinterRawOStream printer(os);
            DI.print(printer);
            os.flush();
            if (first_error.empty()) {
                first_error = "unspecified LLVM error";
            }
        }
        return true;
    }

    std::string &first_error;
};

/* True once the result of the compilation in progress is not wanted any more
 * because the VM quits or the module is being unloaded. */
static bool compileAborted() {
    return g_async_exiting.load(std::memory_order_acquire)
        || g_async_abort.load(std::memory_order_acquire);
}

/* Called after the optimization passes and after code generation. */
static bool checkCompileOutcome(const std::string &unitName,
                                const std::string &llvmError,
                                CompiledObjectResult &result) {
    if (compileAborted()) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "compilation abandoned: the VM is shutting down";
        return false;
    }
    if (!llvmError.empty()) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "LLVM error in unit '" + unitName + "': " + llvmError;
        return false;
    }
    return true;
}

static bool moduleDeclaresPrefix(const llvm::Module &M, llvm::StringRef prefix) {
    for (const llvm::Function &F : M) {
        if (F.isDeclaration() && F.getName().starts_with(prefix)) {
            return true;
        }
    }
    return false;
}

/* Note on llvm::orc::ReOptimizeLayer:
 * We intentionally do NOT attach ORC's ReOptimizeLayer here. ReOptimizeLayer
 * sits on an IRLayer, keeps ThreadSafeModule IR resident in memory, injects
 * call-count instrumentation, and routes calls through RedirectableSymbolManager
 * trampolines. Our architecture instead compiles IR -> relocatable .o on a
 * background thread with a persistent disk ObjectCache and performs zero-trampoline
 * multi-tier re-optimization (e.g., -O1 -> -O3 with fresh Pass 2 PIC feedback)
 * via Smalltalk LLVMOrcEngine + atomic LLVMIRAotSlot swap + deferred refcounted
 * unit reclamation.
 *
 * Widenable condition ordering:
 * LLVM's default<O2/O3> pipeline does NOT run LowerWidenableConditionPass, and
 * @llvm.experimental.widenable.condition() carries memory(inaccessiblemem: readwrite)
 * which inhibits GVN, JumpThreading, and SimpleLoopUnswitch if left unlowered.
 * Whenever a module declares @llvm.experimental.widenable.condition, we ALWAYS
 * run GuardWidening + LoopPredication -> LowerWidenableCondition BEFORE the main
 * GVN/JumpThreading/SimpleLoopUnswitch/O3 passes in BOTH 'spur64' and 'default'
 * pipelines (and LowerWidenableCondition at -O0/-O1 so ISel never sees it).
 */
static bool runOptimizationPasses(llvm::Module &M,
                                  llvm::TargetMachine &TM,
                                  int optLevel,
                                  OrcPipelineMode pipelineMode,
                                  bool hotColdSplit,
                                  std::string &errOut) {
    if (optLevel < 0 || optLevel > 3) {
        errOut = "invalid optLevel (expected 0..3)";
        return false;
    }

    llvm::LoopAnalysisManager LAM;
    llvm::FunctionAnalysisManager FAM;
    llvm::CGSCCAnalysisManager CGAM;
    llvm::ModuleAnalysisManager MAM;

    /* Let a quitting VM stop the pipeline early: skipping the optional passes
     * leaves valid IR, which checkCompileOutcome() then discards. */
    llvm::PassInstrumentationCallbacks PIC;
    PIC.registerShouldRunOptionalPassCallback(
        [](llvm::StringRef, llvm::Any) { return !compileAborted(); });

    llvm::PassBuilder PB(&TM, llvm::PipelineTuningOptions(), std::nullopt, &PIC);
    FAM.registerPass([&] { return PB.buildDefaultAAPipeline(); });
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

    const bool hasWidenable =
        moduleDeclaresPrefix(M, "llvm.experimental.widenable.condition");
    const bool hasMatrix =
        moduleDeclaresPrefix(M, "llvm.matrix.");

    llvm::ModulePassManager MPM;

    if (optLevel == 0) {
        if (hasMatrix || hasWidenable) {
            llvm::FunctionPassManager PrePM;
            if (hasMatrix) {
                PrePM.addPass(llvm::LowerMatrixIntrinsicsPass(/*Minimal=*/true));
            }
            if (hasWidenable) {
                PrePM.addPass(llvm::LowerWidenableConditionPass());
            }
            MPM.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(PrePM)));
        }
        MPM.addPass(PB.buildO0DefaultPipeline(llvm::OptimizationLevel::O0));
        MPM.run(M, MAM);
        return true;
    }

    if (pipelineMode == OrcPipelineMode::Default || optLevel == 1) {
        if (hasMatrix) {
            llvm::FunctionPassManager MatPM;
            MatPM.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
            MatPM.addPass(llvm::LowerMatrixIntrinsicsPass());
            MPM.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(MatPM)));
        }
        if (hasWidenable) {
            llvm::FunctionPassManager WPM;
            if (optLevel >= 2) {
                WPM.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
                WPM.addPass(llvm::SimplifyCFGPass());
                WPM.addPass(llvm::InstCombinePass());
                WPM.addPass(llvm::LoopSimplifyPass());
                WPM.addPass(llvm::LCSSAPass());
                llvm::LoopPassManager WLPM;
                WLPM.addPass(llvm::LoopRotatePass());
                WLPM.addPass(llvm::LoopPredicationPass());
                WPM.addPass(llvm::createFunctionToLoopPassAdaptor(
                    std::move(WLPM), /*UseMemorySSA=*/false));
                WPM.addPass(llvm::GuardWideningPass());
            }
            WPM.addPass(llvm::LowerWidenableConditionPass());
            if (optLevel >= 2) {
                WPM.addPass(llvm::InstCombinePass());
                WPM.addPass(llvm::SimplifyCFGPass());
            }
            MPM.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(WPM)));
        }
        llvm::OptimizationLevel OL = (optLevel == 1)
            ? llvm::OptimizationLevel::O1
            : ((optLevel == 2) ? llvm::OptimizationLevel::O2
                               : llvm::OptimizationLevel::O3);
        MPM.addPass(PB.buildPerModuleDefaultPipeline(OL));
        MPM.run(M, MAM);
        return true;
    }

    /* Custom trimmed Spur64 PassBuilder pipeline (optLevel 2 or 3):
     * Skips C++/ObjC/Coroutines/OpenMP overhead while running IPSCCP +
     * bottom-up CGSCC inlining + SROA when multi-method cluster callees are
     * present, plus high-ROI scalar, ConstraintElimination, guard-widening,
     * loop unswitch/versioning, vectorization, and hot/cold splitting passes. */
    bool hasInlinableInternalCallee = false;
    for (const llvm::Function &F : M) {
        if (!F.isDeclaration()
            && F.hasLocalLinkage()
            && !F.hasFnAttribute(llvm::Attribute::NoInline)
            && !F.use_empty()) {
            for (const llvm::User *U : F.users()) {
                if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(U)) {
                    if (CB->getCalledFunction() == &F
                        && !CB->hasFnAttr(llvm::Attribute::NoInline)) {
                        hasInlinableInternalCallee = true;
                        break;
                    }
                }
            }
            if (hasInlinableInternalCallee) {
                break;
            }
        }
    }

    if (hasInlinableInternalCallee) {
        llvm::FunctionPassManager PreInlFPM;
        PreInlFPM.addPass(llvm::LowerExpectIntrinsicPass());
        PreInlFPM.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
        PreInlFPM.addPass(llvm::EarlyCSEPass(/*UseMemorySSA=*/false));
        PreInlFPM.addPass(llvm::SimplifyCFGPass());
        PreInlFPM.addPass(llvm::InstCombinePass());
        MPM.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(PreInlFPM)));
        MPM.addPass(llvm::IPSCCPPass());

        llvm::ModuleInlinerWrapperPass MIWP(
            llvm::getInlineParamsFromOptLevel(static_cast<unsigned>(optLevel)));
        llvm::FunctionPassManager PostInlCGFPM;
        PostInlCGFPM.addPass(llvm::InstCombinePass());
        PostInlCGFPM.addPass(llvm::SimplifyCFGPass());
        PostInlCGFPM.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
        PostInlCGFPM.addPass(llvm::EarlyCSEPass(/*UseMemorySSA=*/true));
        PostInlCGFPM.addPass(llvm::InstCombinePass());
        PostInlCGFPM.addPass(llvm::SimplifyCFGPass());
        MIWP.getPM().addPass(
            llvm::createCGSCCToFunctionPassAdaptor(std::move(PostInlCGFPM)));
        MIWP.addLateModulePass(llvm::GlobalDCEPass());
        MPM.addPass(std::move(MIWP));
        MPM.addPass(llvm::IPSCCPPass());
    } else {
        MPM.addPass(llvm::AlwaysInlinerPass(/*InsertLifetime=*/false));
    }

    llvm::FunctionPassManager FPM;

    /* Phase 1: SSA promotion & early canonicalization. */
    if (!hasInlinableInternalCallee) {
        FPM.addPass(llvm::LowerExpectIntrinsicPass());
    }
    FPM.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
    if (hasMatrix) {
        FPM.addPass(llvm::LowerMatrixIntrinsicsPass());
    }
    FPM.addPass(llvm::EarlyCSEPass(/*UseMemorySSA=*/true));
    FPM.addPass(llvm::SimplifyCFGPass());
    FPM.addPass(llvm::InstCombinePass());

    /* Phase 2: Guard widening & loop predication BEFORE GVN/JumpThreading/Unswitch,
     * followed immediately by LowerWidenableConditionPass so no unlowered
     * memory(inaccessiblemem: readwrite) widenable.condition intrinsic remains. */
    if (hasWidenable) {
        FPM.addPass(llvm::LoopSimplifyPass());
        FPM.addPass(llvm::LCSSAPass());
        llvm::LoopPassManager PredLPM;
        PredLPM.addPass(llvm::LoopRotatePass());
        PredLPM.addPass(llvm::LoopPredicationPass());
        FPM.addPass(llvm::createFunctionToLoopPassAdaptor(
            std::move(PredLPM), /*UseMemorySSA=*/false));
        FPM.addPass(llvm::GuardWideningPass());
        FPM.addPass(llvm::LowerWidenableConditionPass());
        FPM.addPass(llvm::InstCombinePass());
        FPM.addPass(llvm::SimplifyCFGPass());
    }

    /* Phase 3: Value numbering, threading, constraint elimination & range propagation. */
    FPM.addPass(llvm::JumpThreadingPass());
    FPM.addPass(llvm::CorrelatedValuePropagationPass());
    FPM.addPass(llvm::SimplifyCFGPass());
    FPM.addPass(llvm::InstCombinePass());
    FPM.addPass(llvm::ConstraintEliminationPass());
    FPM.addPass(llvm::GVNPass());
    FPM.addPass(llvm::SCCPPass());
    FPM.addPass(llvm::InstCombinePass());
    if (hasInlinableInternalCallee) {
        FPM.addPass(llvm::SimplifyCFGPass());
        FPM.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
    }

    /* Phase 4: Loop canonicalization, LICM, unswitching (hoists invariant
     * epoch/class/mode guards; non-trivial unswitch enabled at -O3),
     * IndVarSimplify, deletion, and full unrolling.
     * Split into two LoopPassManager adaptors matching upstream
     * PassBuilderPipelines.cpp so MemorySSA is maintained only across LPM1
     * and not invalidated by IndVarSimplify/LoopDeletion/LoopFullUnroll. */
    FPM.addPass(llvm::LoopSimplifyPass());
    FPM.addPass(llvm::LCSSAPass());
    {
        llvm::LoopPassManager LPM1;
        LPM1.addPass(llvm::LoopRotatePass());
        LPM1.addPass(llvm::LICMPass(llvm::LICMOptions()));
        LPM1.addPass(llvm::SimpleLoopUnswitchPass(
            /*NonTrivial=*/(optLevel >= 3), /*Trivial=*/true));
        FPM.addPass(llvm::createFunctionToLoopPassAdaptor(
            std::move(LPM1), /*UseMemorySSA=*/true));

        llvm::LoopPassManager LPM2;
        LPM2.addPass(llvm::IndVarSimplifyPass());
        LPM2.addPass(llvm::LoopDeletionPass());
        LPM2.addPass(llvm::LoopFullUnrollPass(optLevel));
        FPM.addPass(llvm::createFunctionToLoopPassAdaptor(
            std::move(LPM2), /*UseMemorySSA=*/false));
    }

    /* Post-IndVarSimplify constraint elimination (folds redundant Spur64
     * `i - 1` / `i` / `i + 1` stencil bounds checks) and -O3 LoopVersioningLICM
     * before LoopVectorizePass. */
    FPM.addPass(llvm::SimplifyCFGPass());
    FPM.addPass(llvm::InstCombinePass());
    FPM.addPass(llvm::ConstraintEliminationPass());
    if (optLevel >= 3) {
        llvm::LoopPassManager VerLPM;
        VerLPM.addPass(llvm::LoopVersioningLICMPass());
        FPM.addPass(llvm::createFunctionToLoopPassAdaptor(
            std::move(VerLPM), /*UseMemorySSA=*/false));

        llvm::LoopPassManager PostVerLPM;
        PostVerLPM.addPass(llvm::LICMPass(llvm::LICMOptions()));
        FPM.addPass(llvm::createFunctionToLoopPassAdaptor(
            std::move(PostVerLPM), /*UseMemorySSA=*/true));
    }

    /* Phase 5: Auto-vectorization & partial/pragma loop unrolling. */
    FPM.addPass(llvm::LoopVectorizePass());
    FPM.addPass(llvm::SLPVectorizerPass());
    FPM.addPass(llvm::LoopUnrollPass(
        llvm::LoopUnrollOptions(optLevel, /*OnlyWhenForced=*/false,
                                /*ForgetAllSCEV=*/false)));

    /* Phase 6: Late scalar cleanup. */
    FPM.addPass(llvm::InstCombinePass());
    FPM.addPass(llvm::DSEPass());
    FPM.addPass(llvm::ADCEPass());
    FPM.addPass(llvm::SimplifyCFGPass());

    MPM.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(FPM)));

    /* Phase 7: Outline cold bailout/helper regions into internal .cold functions
     * so hot Spur64 loops keep compact I-cache footprint. JITLink resolves the
     * internal .cold helpers directly within the unit's .o text section while
     * the exported __pharo_orc_entry_* wrapper table stays untouched. */
    if (hotColdSplit) {
        MPM.addPass(llvm::HotColdSplittingPass());
    }

    MPM.run(M, MAM);
    return true;
}

/* Pure thread-safe helper: compiles IR/bitcode into a relocatable .o object
 * with cache-invariant wrappers referencing external counter symbols
 * (@__pharo_orc_unit_active and @__pharo_orc_unit_hits). Never touches Spur
 * heap or g_jit! */
static CompiledObjectResult compilePayloadToObject(const std::string &srcBytes,
                                                   bool isBitcode,
                                                   const std::string &unitName,
                                                   int optLevel,
                                                   const CompileEnvSnapshot &env) {
    CompiledObjectResult result;

    bool maybeSpecText = (!isBitcode
                          && (srcBytes.find("!llvmir.aot.speculative") != std::string::npos
                           || srcBytes.find("!llvmir.orc.extern_c") != std::string::npos));
    std::string cacheKeyHex;
    if (env.cache_enabled && !maybeSpecText) {
        cacheKeyHex = computeCacheKeyHex(env, isBitcode, unitName, optLevel, srcBytes);
        bool cachedIsUffi = false;
        if (readObjectCacheFile(env.cache_dir, cacheKeyHex, optLevel, env.emit_e0,
                                result.entries, result.obj_bytes, cachedIsUffi)) {
            {
                std::lock_guard<std::mutex> lk(g_cache_mutex);
                g_cache_hits++;
            }
            result.is_uffi = cachedIsUffi;
            result.ok = true;
            result.cache_hit = true;
            return result;
        }
        {
            std::lock_guard<std::mutex> lk(g_cache_mutex);
            g_cache_misses++;
        }
    }

    if (!env.jtmb) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "JITTargetMachineBuilder unavailable";
        return result;
    }

    std::string llvmError; /* outlives ctx, whose handler writes to it */
    auto ctx = std::make_unique<llvm::LLVMContext>();
    ctx->setDiagnosticHandler(std::make_unique<CompileDiagnosticHandler>(llvmError));
    std::unique_ptr<llvm::Module> M;

    if (isBitcode) {
        llvm::MemoryBufferRef mbRef(llvm::StringRef(srcBytes.data(), srcBytes.size()),
                                    llvm::StringRef(unitName));
        auto mExp = llvm::parseBitcodeFile(mbRef, *ctx);
        if (!mExp) {
            result.error_code = PrimErrBadArgument;
            result.error_msg = "bitcode parse failed: " + llvm::toString(mExp.takeError());
            return result;
        }
        M = std::move(*mExp);
    } else {
        llvm::SMDiagnostic diag;
        M = llvm::parseAssemblyString(llvm::StringRef(srcBytes.data(), srcBytes.size()),
                                      diag, *ctx);
        if (!M) {
            std::string diagStr;
            llvm::raw_string_ostream os(diagStr);
            diag.print(unitName.c_str(), os, /*ShowColors=*/false);
            os.flush();
            result.error_code = PrimErrBadArgument;
            result.error_msg = std::move(diagStr);
            return result;
        }
    }

    M->setModuleIdentifier(unitName);

    llvm::CallingConv::ID e0CC = env.target_triple.isAArch64()
        ? llvm::CallingConv::PreserveNone
        : llvm::CallingConv::GHC;

    /* 1. Security & allowlist checks BEFORE any transformation. */
    std::string errMsg;
    if (!validateModuleSecurity(*M, env.data_layout, e0CC, env.preserve_most_cold_helpers,
                                env.allowed_extern_syms, /*allowExternC=*/false,
                                nullptr, errMsg)) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(errMsg);
        return result;
    }

    /* 2. Extract and validate !llvmir.aot.entries / !llvmir.aot.key and optional !llvmir.aot.speculative metadata. */
    std::vector<UnitEntry> entries;
    if (!extractEntriesMetadata(*M, entries, errMsg)) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(errMsg);
        return result;
    }

    bool isSpeculative = false;
    uint64_t specEpoch = 0ULL;
    if (!extractSpeculativeMetadata(*M, isSpeculative, specEpoch, errMsg)) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(errMsg);
        return result;
    }
    bool isUffi = false;
    if (!extractUffiMetadata(*M, env.allowed_extern_syms, isUffi, errMsg)) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(errMsg);
        return result;
    }

    /* 3. Verify input IR module BEFORE transformation. */
    {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrBadArgument;
            result.error_msg = "input IR verification failed: " + verStr;
            return result;
        }
    }

    /* 4. Set target triple and data layout from LLJIT. */
    M->setTargetTriple(env.target_triple);
    M->setDataLayout(env.data_layout);

    /* 5. Internalize all user-defined functions & globals so units cannot
     *    cross-reference each other or leak internal names. */
    for (llvm::Function &F : *M) {
        if (!F.isDeclaration()) {
            F.setLinkage(llvm::GlobalValue::InternalLinkage);
            F.setVisibility(llvm::GlobalValue::DefaultVisibility);
        }
    }
    for (llvm::GlobalVariable &GV : M->globals()) {
        if (!GV.isDeclaration()) {
            GV.setLinkage((GV.getName().empty() || GV.hasPrivateLinkage())
                ? llvm::GlobalValue::PrivateLinkage
                : llvm::GlobalValue::InternalLinkage);
            GV.setVisibility(llvm::GlobalValue::DefaultVisibility);
        }
    }

    /* 6. Inject position-independent, cache-invariant active-refcount + hit-counter
     *    wrappers referencing per-unit external symbols (@__pharo_orc_unit_active
     *    and @__pharo_orc_unit_hits) resolved via JITLink GOT relocations in each
     *    unit's isolated JITDylib. */
    llvm::Type *i64Ty = llvm::Type::getInt64Ty(*ctx);
    llvm::Type *i32Ty = llvm::Type::getInt32Ty(*ctx);
    llvm::PointerType *ptrTy = llvm::PointerType::getUnqual(*ctx);
    llvm::FunctionType *aotFnTy = llvm::FunctionType::get(
        i64Ty, {ptrTy, ptrTy, ptrTy, i64Ty, i32Ty}, /*isVarArg=*/false);
    llvm::FunctionType *e0FnTy = llvm::FunctionType::get(
        i64Ty, {ptrTy, ptrTy, ptrTy, ptrTy, i64Ty, i64Ty}, /*isVarArg=*/false);

    llvm::Function *execE0Decl = nullptr;
    if (env.emit_e0) {
        if (llvm::GlobalValue *existingGV = M->getNamedValue("llvmir_aot_exec_e0")) {
            execE0Decl = llvm::dyn_cast<llvm::Function>(existingGV);
            if (!execE0Decl) {
                result.error_code = PrimErrBadArgument;
                result.error_msg = "llvmir_aot_exec_e0 must be an external function declaration";
                return result;
            }
            if (!execE0Decl->isDeclaration()) {
                result.error_code = PrimErrBadArgument;
                result.error_msg = "llvmir_aot_exec_e0 must be an external declaration, not defined in module";
                return result;
            }
            if (execE0Decl->getCallingConv() != e0CC) {
                result.error_code = PrimErrBadArgument;
                result.error_msg = "llvmir_aot_exec_e0 has wrong calling convention for target";
                return result;
            }
            if (execE0Decl->getFunctionType() != e0FnTy) {
                result.error_code = PrimErrBadArgument;
                result.error_msg = "llvmir_aot_exec_e0 must have signature i64 (ptr, ptr, ptr, ptr, i64, i64)";
                return result;
            }
        } else {
            execE0Decl = llvm::Function::Create(
                e0FnTy, llvm::GlobalValue::ExternalLinkage,
                "llvmir_aot_exec_e0", M.get());
            execE0Decl->setCallingConv(e0CC);
            execE0Decl->addFnAttr(llvm::Attribute::NoUnwind);
        }
        execE0Decl->setDSOLocal(false);
    }

    auto *activeGV = new llvm::GlobalVariable(
        *M, i64Ty, /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_unit_active");
    activeGV->setDSOLocal(false);

    auto *hitsGV = new llvm::GlobalVariable(
        *M, llvm::ArrayType::get(i64Ty, entries.size()),
        /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_unit_hits");
    hitsGV->setDSOLocal(false);

    llvm::Constant *one64 = llvm::ConstantInt::get(i64Ty, 1ULL);
    llvm::Constant *zero64 = llvm::ConstantInt::get(i64Ty, 0ULL);

    for (size_t k = 0; k < entries.size(); k++) {
        llvm::Function *userFn = M->getFunction(entries[k].fn_name);
        std::string wName = "__pharo_orc_entry_" + std::to_string(k);

        llvm::Function *wrapper = llvm::Function::Create(
            aotFnTy, llvm::GlobalValue::ExternalLinkage, wName, M.get());
        wrapper->addFnAttr(llvm::Attribute::NoUnwind);
        wrapper->addFnAttr(llvm::Attribute::NoInline);
        for (unsigned ai = 0; ai < userFn->arg_size() && ai < wrapper->arg_size(); ++ai) {
            const llvm::Argument *srcArg = userFn->getArg(ai);
            llvm::Argument *dstArg = wrapper->getArg(ai);
            if (srcArg->hasNoAliasAttr()) {
                dstArg->addAttr(llvm::Attribute::NoAlias);
            }
            if (srcArg->hasNonNullAttr()) {
                dstArg->addAttr(llvm::Attribute::NonNull);
            }
            if (srcArg->hasAttribute(llvm::Attribute::NoUndef)) {
                dstArg->addAttr(llvm::Attribute::NoUndef);
            }
            if (llvm::MaybeAlign ma = srcArg->getParamAlign()) {
                dstArg->addAttr(llvm::Attribute::getWithAlignment(*ctx, *ma));
            }
            if (uint64_t db = srcArg->getDereferenceableBytes()) {
                dstArg->addAttr(llvm::Attribute::getWithDereferenceableBytes(*ctx, db));
            }
        }

        llvm::BasicBlock *bb = llvm::BasicBlock::Create(*ctx, "entry", wrapper);
        llvm::IRBuilder<> B(bb);

        /* Increment active counter (volatile so optimizer never eliminates inc/dec). */
        llvm::Value *a0 = B.CreateLoad(i64Ty, activeGV, /*isVolatile=*/true);
        llvm::Value *a1 = B.CreateAdd(a0, one64);
        B.CreateStore(a1, activeGV, /*isVolatile=*/true);

        /* Increment per-entry hit counter. */
        llvm::Value *hitsElemPtr = B.CreateInBoundsGEP(
            i64Ty, hitsGV, llvm::ConstantInt::get(i64Ty, static_cast<uint64_t>(k)));
        llvm::Value *h0 = B.CreateLoad(i64Ty, hitsElemPtr, /*isVolatile=*/false);
        llvm::Value *h1 = B.CreateAdd(h0, one64);
        B.CreateStore(h1, hitsElemPtr, /*isVolatile=*/false);

        /* Call user function (non-tail & NoInline so active decrement runs on return
         * and userFn keeps its formal parameter attributes & hot/cold structure). */
        llvm::SmallVector<llvm::Value *, 5> args;
        for (llvm::Argument &arg : wrapper->args()) {
            args.push_back(&arg);
        }
        llvm::CallInst *res = B.CreateCall(userFn, args);
        res->setTailCallKind(llvm::CallInst::TCK_None);
        res->addFnAttr(llvm::Attribute::NoInline);

        /* Decrement active counter. */
        llvm::Value *a2 = B.CreateLoad(i64Ty, activeGV, /*isVolatile=*/true);
        llvm::Value *a3 = B.CreateSub(a2, one64);
        B.CreateStore(a3, activeGV, /*isVolatile=*/true);

        B.CreateRet(res);

        if (env.emit_e0) {
            std::string e0Name = "__pharo_orc_e0_" + std::to_string(k);
            llvm::Function *e0Fn = llvm::Function::Create(
                e0FnTy, llvm::GlobalValue::ExternalLinkage, e0Name, M.get());
            e0Fn->setCallingConv(e0CC);
            e0Fn->addFnAttr(llvm::Attribute::NoUnwind);

            llvm::BasicBlock *e0bb = llvm::BasicBlock::Create(*ctx, "entry", e0Fn);
            llvm::IRBuilder<> EB(e0bb);
            /* args: (%vm, %ip, %sp, %fp, %tos, %method)
             * tail call @llvmir_aot_exec_e0(%vm, @__pharo_orc_entry_<k>, %sp, %fp, 0, %method) */
            llvm::Value *vmArg     = e0Fn->getArg(0);
            llvm::Value *spArg     = e0Fn->getArg(2);
            llvm::Value *fpArg     = e0Fn->getArg(3);
            llvm::Value *methodArg = e0Fn->getArg(5);

            llvm::CallInst *tc = EB.CreateCall(
                execE0Decl, {vmArg, wrapper, spArg, fpArg, zero64, methodArg});
            tc->setCallingConv(e0CC);
            tc->setTailCallKind(llvm::CallInst::TCK_MustTail);
            EB.CreateRet(tc);
        }
    }

    /* 7. Verify module after wrapper injection. */
    {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "post-wrapper IR verification failed: " + verStr;
            return result;
        }
    }

    /* 8. Create thread-local TargetMachine & run New Pass Manager optimization pipeline. */
    llvm::orc::JITTargetMachineBuilder localJTMB = *env.jtmb;
    switch (optLevel) {
        case 0:
            localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::None);
            break;
        case 1:
            localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Less);
            break;
        case 2:
            localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Default);
            break;
        default:
            localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Aggressive);
            break;
    }
    auto tmExp = localJTMB.createTargetMachine();
    if (!tmExp) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "createTargetMachine failed: " + llvm::toString(tmExp.takeError());
        return result;
    }
    std::unique_ptr<llvm::TargetMachine> TM = std::move(*tmExp);

    if (!runOptimizationPasses(*M, *TM, optLevel, env.pipeline_mode,
                               env.hot_cold_split, errMsg)) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = std::move(errMsg);
        return result;
    }
    if (!checkCompileOutcome(unitName, llvmError, result)) {
        return result;
    }

    if (env.verify_each) {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "post-opt IR verification failed: " + verStr;
            return result;
        }
    }

    /* 9. Emit relocatable ELF/Mach-O .o object bytes into memory. */
    llvm::SmallVector<char, 0> objVec;
    {
        llvm::raw_svector_ostream objOS(objVec);
        llvm::legacy::PassManager codegenPM;
        if (TM->addPassesToEmitFile(codegenPM, objOS, nullptr,
                                    llvm::CodeGenFileType::ObjectFile)) {
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "TargetMachine cannot emit relocatable object file";
            return result;
        }
        codegenPM.run(*M);
    }
    if (!checkCompileOutcome(unitName, llvmError, result)) {
        return result;
    }

    if (objVec.empty()) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "TargetMachine emitted empty object file";
        return result;
    }

    result.obj_bytes.assign(objVec.data(), objVec.size());
    result.entries = std::move(entries);
    result.is_speculative = isSpeculative;
    result.is_uffi = isUffi;
    result.spec_epoch = specEpoch;

    /* 10. Best-effort atomic store to persistent disk ObjectCache (never fails compile;
     *     speculative units are epoch-bound to the live session and never cached on disk). */
    if (!isSpeculative && env.cache_enabled && !cacheKeyHex.empty()) {
        if (writeObjectCacheFileAtomic(env.cache_dir, cacheKeyHex, optLevel,
                                       env.emit_e0, isUffi, result.entries, result.obj_bytes,
                                       env.cache_max_bytes)) {
            std::lock_guard<std::mutex> lk(g_cache_mutex);
            g_cache_stores++;
        }
    }

    result.ok = true;
    result.cache_hit = false;
    return result;
}

/* VM-thread-only finalization: links relocatable .o into a fresh per-unit
 * JITDylib, binds @__pharo_orc_unit_active / @__pharo_orc_unit_hits to newly
 * allocated UnitCounters, resolves wrapper pointers, and inserts UnitRecord. */
static bool materializeObjectUnit(const std::string &unitName,
                                  CompiledObjectResult &compiled,
                                  int64_t &outUnitHandle,
                                  std::string &errOut,
                                  sqInt &errCodeOut) {
    if (g_llvm_poisoned.load(std::memory_order_acquire)) {
        errCodeOut = PrimErrUnsupported;
        errOut = "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM";
        return false;
    }
    if (!ensureJIT()) {
        errCodeOut = PrimErrGenericFailure;
        errOut = g_last_error;
        return false;
    }
    if (!compiled.ok || compiled.entries.empty() || compiled.obj_bytes.empty()) {
        errCodeOut = PrimErrGenericFailure;
        errOut = compiled.error_msg.empty() ? "invalid compiled object result" : compiled.error_msg;
        return false;
    }

    uint32_t unitId = g_next_unit_id++;
    if (unitId == 0U) {
        unitId = g_next_unit_id++;
    }
    auto counters = std::make_unique<UnitCounters>(compiled.entries.size());

    auto jdExp = g_jit->createJITDylib("unit_" + std::to_string(unitId));
    if (!jdExp) {
        errCodeOut = PrimErrGenericFailure;
        errOut = "LLJIT::createJITDylib failed: " + llvm::toString(jdExp.takeError());
        return false;
    }
    llvm::orc::JITDylib &unitJD = *jdExp;
    llvm::orc::JITDylibSP unitJDSP(&unitJD);
    unitJD.addToLinkOrder(g_jit->getMainJITDylib(),
                          llvm::orc::JITDylibLookupFlags::MatchExportedSymbolsOnly);
    if (compiled.is_extern_c) {
        if (g_custom_extern_dylib) {
            unitJD.addToLinkOrder(*g_custom_extern_dylib,
                                  llvm::orc::JITDylibLookupFlags::MatchExportedSymbolsOnly);
        }
        for (auto it = g_loaded_libraries.rbegin(); it != g_loaded_libraries.rend(); ++it) {
            if (it->jd) {
                unitJD.addToLinkOrder(*it->jd,
                                      llvm::orc::JITDylibLookupFlags::MatchExportedSymbolsOnly);
            }
        }
        if (g_host_process_dylib) {
            unitJD.addToLinkOrder(*g_host_process_dylib,
                                  llvm::orc::JITDylibLookupFlags::MatchExportedSymbolsOnly);
        }
    }
    llvm::orc::ResourceTrackerSP rt = unitJD.createResourceTracker();

    auto cleanupUnitJD = [&]() {
        if (rt) {
            llvm::consumeError(rt->remove());
            rt.reset();
        }
        if (unitJDSP) {
            llvm::consumeError(g_jit->getExecutionSession().removeJITDylib(*unitJDSP));
            unitJDSP.reset();
        }
    };

    llvm::orc::SymbolMap counterSyms;
    counterSyms[g_jit->mangleAndIntern("__pharo_orc_unit_active")] =
        llvm::orc::ExecutorSymbolDef(
            llvm::orc::ExecutorAddr::fromPtr(&counters->active),
            llvm::JITSymbolFlags::Exported);
    counterSyms[g_jit->mangleAndIntern("__pharo_orc_unit_hits")] =
        llvm::orc::ExecutorSymbolDef(
            llvm::orc::ExecutorAddr::fromPtr(counters->hits.get()),
            llvm::JITSymbolFlags::Exported);

    if (llvm::Error err = unitJD.define(
            llvm::orc::absoluteSymbols(std::move(counterSyms)), rt)) {
        cleanupUnitJD();
        errCodeOut = PrimErrGenericFailure;
        errOut = "JITDylib::define unit counter symbols failed: " + llvm::toString(std::move(err));
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(g_es_err_mutex);
        g_last_es_error.clear();
    }
    auto appendESError = [](std::string &msg) {
        std::lock_guard<std::mutex> lk(g_es_err_mutex);
        if (!g_last_es_error.empty() && msg.find(g_last_es_error) == std::string::npos) {
            msg += " (" + g_last_es_error + ")";
        }
        g_last_es_error.clear();
    };

    auto objBuf = llvm::MemoryBuffer::getMemBufferCopy(
        llvm::StringRef(compiled.obj_bytes.data(), compiled.obj_bytes.size()),
        llvm::StringRef(unitName));
    if (llvm::Error err = g_jit->addObjectFile(rt, std::move(objBuf))) {
        errCodeOut = PrimErrGenericFailure;
        errOut = "LLJIT::addObjectFile failed: " + llvm::toString(std::move(err));
        appendESError(errOut);
        cleanupUnitJD();
        return false;
    }

    bool emitE0 = (g_layout.has_jit != 0U)
               && !compiled.is_primitive
               && !compiled.is_generic_dispatcher;
    std::vector<UnitEntry> entries = std::move(compiled.entries);
    for (size_t k = 0; k < entries.size(); k++) {
        std::string wName = "__pharo_orc_entry_" + std::to_string(k);
        auto addrExp = g_jit->lookup(unitJD, wName);
        if (!addrExp) {
            errCodeOut = PrimErrGenericFailure;
            errOut = "LLJIT::lookup('" + wName + "') failed: " +
                     llvm::toString(addrExp.takeError());
            appendESError(errOut);
            cleanupUnitJD();
            return false;
        }
        entries[k].fn_ptr = addrExp->toPtr<void *>();

        if (emitE0) {
            std::string e0Name = "__pharo_orc_e0_" + std::to_string(k);
            auto e0Exp = g_jit->lookup(unitJD, e0Name);
            if (!e0Exp) {
                errCodeOut = PrimErrGenericFailure;
                errOut = "LLJIT::lookup('" + e0Name + "') failed: " +
                         llvm::toString(e0Exp.takeError());
                appendESError(errOut);
                cleanupUnitJD();
                return false;
            }
            entries[k].e0_ptr = e0Exp->toPtr<void *>();
        }
        if (compiled.is_primitive) {
            std::string invName = "__pharo_orc_invoke_" + std::to_string(k);
            auto invExp = g_jit->lookup(unitJD, invName);
            if (!invExp) {
                errCodeOut = PrimErrGenericFailure;
                errOut = "LLJIT::lookup('" + invName + "') failed: " +
                         llvm::toString(invExp.takeError());
                appendESError(errOut);
                cleanupUnitJD();
                return false;
            }
            entries[k].invoke_ptr = invExp->toPtr<void *>();
        }
    }

    uint32_t unitIdx = static_cast<uint32_t>(g_units.size());
    for (uint32_t i = 0; i < g_units.size(); i++) {
        if (!g_units[i].in_use) {
            unitIdx = i;
            break;
        }
    }
    if (unitIdx == g_units.size()) {
        if (g_units.size() >= 0xFFFFFFU) {
            cleanupUnitJD();
            errCodeOut = PrimErrNoMemory;
            errOut = "unit handle table exhausted";
            return false;
        }
        g_units.emplace_back();
    }

    UnitRecord &rec = g_units[unitIdx];
    rec.in_use = true;
    rec.retired = false;
    rec.reclaimed = false;
    rec.is_speculative = compiled.is_speculative;
    rec.is_uffi = compiled.is_uffi;
    rec.is_extern_c = compiled.is_extern_c;
    rec.is_primitive = compiled.is_primitive;
    rec.is_generic_dispatcher = compiled.is_generic_dispatcher;
    rec.spec_epoch = compiled.spec_epoch;
    rec.gen = nextGen(rec.gen);
    rec.unit_id = unitId;
    rec.live_slot_count = 0U;
    rec.name = unitName;
    rec.jd = std::move(unitJDSP);
    rec.rt = std::move(rt);
    rec.counters = std::move(counters);
    rec.entries = std::move(entries);

    outUnitHandle = packHandle(g_session_id, rec.gen, unitIdx, HANDLE_UNIT);
    return true;
}

static sqInt compileModuleImpl(bool isBitcode) {
    tryReclaimRetired();

    if (interpreterProxy->methodArgumentCount() != 3) {
        return failWith(PrimErrBadNumArgs, "Bad argument count");
    }
    if (!g_enabled.load(std::memory_order_acquire)) {
        return failWith(PrimErrNoModification,
                        "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
    }

    sqInt srcOop = interpreterProxy->stackValue(2);
    sqInt nameOop = interpreterProxy->stackValue(1);
    sqInt optOop = interpreterProxy->stackValue(0);

    std::string srcBytes, unitName;
    if (!extractBytes(srcOop, srcBytes) || !extractBytes(nameOop, unitName)) {
        return failWith(PrimErrBadArgument, "source and name must be byte objects");
    }
    if (!interpreterProxy->isIntegerObject(optOop)) {
        return failWith(PrimErrBadArgument, "optLevel must be a SmallInteger (0..3)");
    }
    sqInt optLevel = interpreterProxy->integerValueOf(optOop);
    if (optLevel < 0 || optLevel > 3) {
        return failWith(PrimErrBadArgument, "optLevel must be in range 0..3");
    }
    if (unitName.empty()) {
        unitName = "orc_unit";
    }

    if (g_llvm_poisoned.load(std::memory_order_acquire)) {
        return failWith(PrimErrUnsupported,
                        "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
    }

    if (!ensureJIT()) {
        return failWithCurrent(PrimErrGenericFailure);
    }

    CompileEnvSnapshot env = captureCompileEnv();
    CompiledObjectResult compiled = compilePayloadToObject(
        srcBytes, isBitcode, unitName, static_cast<int>(optLevel), env);
    if (!compiled.ok) {
        return failWith(compiled.error_code, compiled.error_msg);
    }

    int64_t handle = 0;
    std::string matErr;
    sqInt matErrCode = PrimErrGenericFailure;
    if (!materializeObjectUnit(unitName, compiled, handle, matErr, matErrCode)) {
        return failWith(matErrCode, matErr);
    }

    g_last_error.clear();
    return interpreterProxy->methodReturnInteger(static_cast<sqInt>(handle));
}

/* =========================================================================
 * Background OS-Thread Async Compilation Worker
 * ========================================================================= */

static void resetAsyncJobSlot(AsyncJobRecord &job, bool bumpGen) {
    job.status = AsyncJobStatus::FREE;
    if (bumpGen) {
        job.gen = nextGen(job.gen);
    }
    job.cancel_requested = false;
    job.polled_cancelled = false;
    job.sema_index = 0;
    job.cancel_seq = 0;
    job.src_bytes.clear();
    job.unit_name.clear();
    job.env = CompileEnvSnapshot{};
    job.result = CompiledObjectResult{};
}

static void asyncWorkerLoop() {
    for (;;) {
        uint32_t idx = 0;
        std::string srcBytes;
        std::string unitName;
        bool isBitcode = false;
        int optLevel = 2;
        CompileEnvSnapshot env;

        {
            std::unique_lock<std::mutex> lk(g_async_mutex);
            g_async_cv.wait(lk, [] {
                return g_async_shutdown || !g_async_queue.empty();
            });
            if (g_async_shutdown) {
                return;
            }
            idx = g_async_queue.front();
            g_async_queue.pop_front();

            AsyncJobRecord &job = g_async_jobs[idx];
            if (job.status != AsyncJobStatus::QUEUED) {
                continue;
            }
            if (job.cancel_requested) {
                job.status = AsyncJobStatus::CANCELLED;
                job.cancel_seq = ++g_async_cancel_seq;
                job.sema_index = 0;
                job.src_bytes.clear();
                job.env = CompileEnvSnapshot{};
                job.result = CompiledObjectResult{};
                continue;
            }
            job.status = AsyncJobStatus::COMPILING;
            srcBytes = std::move(job.src_bytes);
            unitName = job.unit_name;
            isBitcode = job.is_bitcode;
            optLevel = job.opt_level;
            env = std::move(job.env);
            job.env = CompileEnvSnapshot{};
        }

        CompiledObjectResult res;
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            res.ok = false;
            res.error_code = PrimErrUnsupported;
            res.error_msg = "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM";
        } else {
            try {
                res = compilePayloadToObject(srcBytes, isBitcode, unitName, optLevel, env);
            } catch (const LLVMFatalErrorException &ex) {
                g_llvm_poisoned.store(true, std::memory_order_release);
                g_enabled.store(false, std::memory_order_release);
                res.ok = false;
                res.error_code = PrimErrGenericFailure;
                res.error_msg = (ex.what() && *ex.what())
                    ? ex.what()
                    : "LLVM fatal error on async worker thread (plugin poisoned)";
            } catch (const std::bad_alloc &) {
                res.ok = false;
                res.error_code = PrimErrNoMemory;
                res.error_msg = "out of memory (std::bad_alloc) on async worker thread";
            } catch (const std::exception &ex) {
                res.ok = false;
                res.error_code = PrimErrGenericFailure;
                res.error_msg = (ex.what() && *ex.what())
                    ? ex.what()
                    : "C++ exception on async worker thread";
            } catch (...) {
                res.ok = false;
                res.error_code = PrimErrGenericFailure;
                res.error_msg = "unhandled C++ exception on async worker thread";
            }
        }

        {
            std::lock_guard<std::mutex> lk(g_async_mutex);
            AsyncJobRecord &job = g_async_jobs[idx];
            if (g_async_shutdown || job.polled_cancelled) {
                /* Already shut down or caller already observed -2; discard & free slot. */
                resetAsyncJobSlot(job, /*bumpGen=*/false);
            } else if (job.cancel_requested) {
                /* Cancelled while compiling: discard compiled object immediately so
                 * zero bytes are retained, and allow pollAsync to observe -2 (or be
                 * automatically recycled if never polled). Never signal a cancelled job. */
                job.status = AsyncJobStatus::CANCELLED;
                job.cancel_seq = ++g_async_cancel_seq;
                job.sema_index = 0;
                job.src_bytes.clear();
                job.env = CompileEnvSnapshot{};
                job.result = CompiledObjectResult{};
            } else {
                job.result = std::move(res);
                job.status = job.result.ok ? AsyncJobStatus::READY : AsyncJobStatus::FAILED;
                job.env = CompileEnvSnapshot{};
                if (!g_async_shutdown
                 && !job.cancel_requested
                 && !job.polled_cancelled
                 && job.sema_index > 0
                 && !g_async_exiting.load(std::memory_order_acquire)
                 && interpreterProxy
                 && interpreterProxy->signalSemaphoreWithIndex) {
                    /* Signal while holding g_async_mutex so primitiveCancelAsync cannot
                     * race to unregister/reuse the semaphore index before signaling. */
                    interpreterProxy->signalSemaphoreWithIndex(job.sema_index);
                }
            }
        }
    }
}

static void *asyncWorkerThreadMain(void * /*arg*/) {
    /* Block asynchronous signals (VM heartbeat / IO) on the LLVM compiler
     * thread while keeping synchronous fault signals unmasked. */
    sigset_t mask;
    sigfillset(&mask);
    sigdelset(&mask, SIGSEGV);
    sigdelset(&mask, SIGBUS);
    sigdelset(&mask, SIGFPE);
    sigdelset(&mask, SIGILL);
    sigdelset(&mask, SIGABRT);
    sigdelset(&mask, SIGTRAP);
    (void)pthread_sigmask(SIG_BLOCK, &mask, nullptr);

    asyncWorkerLoop();
    g_async_worker_alive.store(false, std::memory_order_release);
    return nullptr;
}

/* With g_async_mutex held: make the worker leave its loop after the current job. */
static void requestAsyncWorkerStop() {
    g_async_shutdown = true;
    g_async_queue.clear();
    for (AsyncJobRecord &job : g_async_jobs) {
        if (job.status == AsyncJobStatus::COMPILING) {
            job.cancel_requested = true;
            job.polled_cancelled = true;
            job.sema_index = 0;
        } else if (job.status != AsyncJobStatus::FREE) {
            resetAsyncJobSlot(job, /*bumpGen=*/true);
        }
    }
}

/* Module unload: the code of the worker is about to be unmapped, so wait for it
 * without a limit. The abort flag keeps that short. */
static void shutdownAsyncWorker() {
    bool haveWorker = false;
    pthread_t workerToJoin{};
    {
        std::lock_guard<std::mutex> lk(g_async_mutex);
        g_async_abort.store(true, std::memory_order_release);
        requestAsyncWorkerStop();
        if (g_async_worker_started) {
            workerToJoin = g_async_worker;
            haveWorker = g_async_worker_pid == getpid();
            g_async_worker_started = false;
        }
    }
    g_async_cv.notify_all();

    if (haveWorker) {
        (void)pthread_join(workerToJoin, nullptr);
    }

    {
        std::lock_guard<std::mutex> lk(g_async_mutex);
        g_async_queue.clear();
        for (AsyncJobRecord &job : g_async_jobs) {
            resetAsyncJobSlot(job, /*bumpGen=*/true);
        }
        g_async_shutdown = false;
        g_async_abort.store(false, std::memory_order_release);
    }
}

/* Process exit: stop every compilation, waiting at most g_exit_wait_ms. Answers
 * true when no LLVM code runs any more, so that static destructors may run.
 * May be called from a signal handler of the VM (SIGTERM, SIGSEGV), on any
 * thread, even one that was interrupted inside LLVM or inside this plugin:
 * hence the polling instead of blocking on a mutex or a condition variable. */
static bool stopCompilationForExit() noexcept {
    using Clock = std::chrono::steady_clock;
    const Clock::time_point deadline =
        Clock::now() + std::chrono::milliseconds(g_exit_wait_ms);
    auto waitUntil = [&](auto &&condition) {
        while (!condition()) {
            if (Clock::now() >= deadline) {
                return false;
            }
            usleep(1000);
        }
        return true;
    };

    g_async_exiting.store(true, std::memory_order_seq_cst);

    if (g_in_primitive.load(std::memory_order_seq_cst)) {
        if (pthread_equal(pthread_self(), g_primitive_thread)) {
            return false; /* this very thread was interrupted in the plugin */
        }
        if (!waitUntil([] { return !g_in_primitive.load(std::memory_order_seq_cst); })) {
            return false;
        }
    }

    if (!g_async_worker_started || g_async_worker_pid != getpid()) {
        return true;
    }
    if (pthread_equal(pthread_self(), g_async_worker)) {
        return false; /* the compiler thread itself crashed */
    }
    if (!waitUntil([] { return g_async_mutex.try_lock(); })) {
        return false;
    }
    requestAsyncWorkerStop();
    g_async_mutex.unlock();
    g_async_cv.notify_all();

    if (!waitUntil([] { return !g_async_worker_alive.load(std::memory_order_acquire); })) {
        return false;
    }
    /* Only the end of the thread is left (its thread_local destructors). */
    (void)pthread_join(g_async_worker, nullptr);
    g_async_worker_started = false;
    return true;
}

static void registerVMExitHook(bool install) {
    auto fn = reinterpret_cast<RegisterExitHookFn>(
        dlsym(RTLD_DEFAULT, install ? "ioRegisterExitHook" : "ioUnregisterExitHook"));
    if (fn) {
        (void)fn(orcVMExitHook);
    }
}

} // anonymous namespace


/* =========================================================================
 * GDB JIT Interface Symbols (Exported from Plugin Object)
 * =========================================================================
 * Defined directly in LLVMOrcPlugin.cpp.o (rather than relying on
 * JITLoaderGDB.cpp.o in libLLVMOrcTargetProcess.a) so -Wl,--exclude-libs,ALL
 * cannot hide __jit_debug_descriptor / __jit_debug_register_code from GDB or
 * dlsym, while llvm_orc_registerJITLoaderGDBAllocAction remains hidden. */

ORC_EXPORT(struct jit_descriptor) __jit_debug_descriptor = {
    1, JIT_NOACTION, nullptr, nullptr
};

ORC_EXPORT(void) __attribute__((noinline))
__jit_debug_register_code(void) {
    asm volatile("" ::: "memory");
}

extern "C" llvm::orc::shared::CWrapperFunctionBuffer
llvm_orc_registerJITLoaderGDBAllocAction(const char *ArgData, size_t ArgSize) {
    using namespace llvm::orc::shared;
    return WrapperFunction<SPSError(SPSExecutorAddrRange, bool)>::handle(
               ArgData, ArgSize,
               [](llvm::orc::ExecutorAddrRange DebugObjRange,
                  bool AutoRegisterCode) -> llvm::Error {
                   static std::mutex s_gdb_mutex;
                   auto *entry = new jit_code_entry;
                   entry->symfile_addr = DebugObjRange.Start.toPtr<const char *>();
                   entry->symfile_size = DebugObjRange.size();
                   entry->prev_entry = nullptr;
                   {
                       std::lock_guard<std::mutex> lk(s_gdb_mutex);
                       entry->next_entry = __jit_debug_descriptor.first_entry;
                       if (__jit_debug_descriptor.first_entry) {
                           __jit_debug_descriptor.first_entry->prev_entry = entry;
                       }
                       __jit_debug_descriptor.first_entry = entry;
                       __jit_debug_descriptor.relevant_entry = entry;
                       __jit_debug_descriptor.action_flag = JIT_REGISTER_FN;
                       if (AutoRegisterCode) {
                           __jit_debug_register_code();
                       }
                   }
                   return llvm::Error::success();
               })
        .release();
}

/* =========================================================================
 * Pharo VM Plugin Lifecycle Entry Points
 * ========================================================================= */

ORC_EXPORT(const char *)
getModuleName(void) {
    return kModuleName;
}

ORC_EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter) {
    try {
        interpreterProxy = anInterpreter;
        return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
            && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
    } catch (...) {
        return 0;
    }
}

ORC_EXPORT(sqInt)
initialiseModule(void) {
    try {
        g_last_error.clear();
        g_vm_iface = nullptr;
        g_vm_abi_version = 0U;
        std::memset(&g_layout, 0, sizeof(g_layout));

        /* Dynamic lookup so plugin has zero hard link dependency on libPharoVMCore
         * and fails cleanly when loaded on a non-AOT VM. */
        auto getIface = reinterpret_cast<GetVMInterfaceFn>(
            dlsym(RTLD_DEFAULT, "llvmir_orc_vm_interface"));
        if (!getIface) {
            g_last_error = "llvmir_orc_vm_interface not found (VM built without LLVM_IR_AOT)";
            return 0;
        }

        uint32_t negotiatedAbi = LLVMIR_ORC_ABI_VERSION;
        const LLVMIRVMOrcInterface *iface = getIface(LLVMIR_ORC_ABI_VERSION);
        if (!iface) {
            negotiatedAbi = LLVMIR_ORC_ABI_VERSION_V3;
            iface = getIface(LLVMIR_ORC_ABI_VERSION_V3);
        }
        if (!iface) {
            negotiatedAbi = LLVMIR_ORC_ABI_VERSION_V2;
            iface = getIface(LLVMIR_ORC_ABI_VERSION_V2);
        }
        if (!iface) {
            negotiatedAbi = LLVMIR_ORC_ABI_VERSION_V1;
            iface = getIface(LLVMIR_ORC_ABI_VERSION_V1);
        }
        if (!iface || iface->abi_version != negotiatedAbi) {
            g_last_error = "llvmir_orc_vm_interface ABI version mismatch";
            return 0;
        }

        LLVMIRVMLayoutInfo layout = {};
        iface->get_layout(&layout);
        const uint32_t expectedLayoutAbi =
            (negotiatedAbi >= LLVMIR_ORC_ABI_VERSION_V2) ? LLVMIR_ORC_ABI_VERSION_V2 : negotiatedAbi;
        if (layout.abi_version != expectedLayoutAbi || layout.has_aot == 0U) {
            g_last_error = "VM AOT layout unavailable or ABI mismatch";
            return 0;
        }

        g_vm_iface = iface;
        g_vm_abi_version = negotiatedAbi;
        g_layout = layout;
        g_async_exiting.store(false, std::memory_order_release);

        g_exit_wait_ms = kDefaultExitWaitMs;
        if (const char *waitEnv = std::getenv("PHARO_LLVM_ORC_EXIT_WAIT_MS")) {
            char *endPtr = nullptr;
            long ms = std::strtol(waitEnv, &endPtr, 10);
            if (endPtr != waitEnv && *endPtr == '\0' && ms >= 0L) {
                g_exit_wait_ms = std::min(ms, kMaxExitWaitMs);
            }
        }
        registerVMExitHook(true);

        g_preserve_most_cold_helpers = false;
        if (auto *pmFlag = reinterpret_cast<const uint32_t *>(
                dlsym(RTLD_DEFAULT, "llvmir_aot_preserve_most_cold_helpers"))) {
            g_preserve_most_cold_helpers = (*pmFlag != 0U);
        }

        if (!g_fatal_handler_installed) {
            llvm::install_fatal_error_handler(orcFatalErrorHandler, nullptr);
            g_fatal_handler_installed = true;
        }

        if (!g_llvm_targets_initialized) {
            llvm::InitializeNativeTarget();
            llvm::InitializeNativeTargetAsmPrinter();
            llvm::InitializeNativeTargetAsmParser();
            g_llvm_targets_initialized = true;
        }

        initHostInfo();

        /* Non-zero 14-bit session ID mixed from 32-bit random/pid/time/counter
         * so handles from saved snapshots or prior sessions fail cleanly. */
        uint16_t prevSession = g_session_id;
        uint32_t rnd = 0U;
        try {
            std::random_device rd;
            rnd = rd();
        } catch (...) {
            rnd = 0x9E3779B9U;
        }
        uint32_t mix = rnd
                     ^ static_cast<uint32_t>(std::time(nullptr))
                     ^ (static_cast<uint32_t>(getpid()) << 5)
                     ^ (static_cast<uint32_t>(++g_session_counter) * 2654435761U);
        g_session_id = static_cast<uint16_t>((mix ^ (mix >> 14) ^ (mix >> 28)) & 0x3FFFU);
        if (g_session_id == 0U || g_session_id == prevSession) {
            g_session_id = static_cast<uint16_t>((prevSession + 1U) & 0x3FFFU);
            if (g_session_id == 0U) {
                g_session_id = 1U;
            }
        }

        const char *env = std::getenv("PHARO_LLVM_ORC");
        g_enabled.store(env != nullptr && std::strcmp(env, "1") == 0,
                        std::memory_order_release);
        g_verify_each = false;
        g_dump_obj = false;

        const char *perfEnv = std::getenv("PHARO_LLVM_ORC_PERF");
        g_enable_perf.store(perfEnv != nullptr && std::strcmp(perfEnv, "1") == 0,
                            std::memory_order_relaxed);
        const char *gdbEnv = std::getenv("PHARO_LLVM_ORC_GDB");
        g_enable_gdb.store(gdbEnv != nullptr && std::strcmp(gdbEnv, "1") == 0,
                           std::memory_order_relaxed);

        OrcPipelineMode initPipeline = OrcPipelineMode::Spur64;
        if (const char *pipeEnv = std::getenv("PHARO_LLVM_ORC_PIPELINE")) {
            if (std::strcmp(pipeEnv, "default") == 0) {
                initPipeline = OrcPipelineMode::Default;
            }
        }
        g_pipeline_mode.store(static_cast<uint8_t>(initPipeline), std::memory_order_release);

        bool initHotColdSplit = true;
        if (const char *hcsEnv = std::getenv("PHARO_LLVM_ORC_HOT_COLD_SPLIT")) {
            if (isCacheDirDisabledToken(hcsEnv)) {
                initHotColdSplit = false;
            }
        }
        g_hot_cold_split.store(initHotColdSplit, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lk(g_cache_mutex);
            g_cache_enabled = false;
            g_cache_dir.clear();
            g_cache_max_bytes = kDefaultCacheMaxBytes;
            g_cache_hits = 0;
            g_cache_misses = 0;
            g_cache_stores = 0;

            const char *maxMbEnv = std::getenv("PHARO_LLVM_ORC_CACHE_MAX_MB");
            if (maxMbEnv && *maxMbEnv) {
                char *endPtr = nullptr;
                long long mb = std::strtoll(maxMbEnv, &endPtr, 10);
                if (endPtr != maxMbEnv && *endPtr == '\0' && mb >= 1LL) {
                    uint64_t cappedMb = static_cast<uint64_t>(std::min<long long>(mb, 1048576LL));
                    g_cache_max_bytes = cappedMb * 1024ULL * 1024ULL;
                }
            }

            const char *cacheDirEnv = std::getenv("PHARO_LLVM_ORC_CACHE_DIR");
            if (!isCacheDirDisabledToken(cacheDirEnv)) {
                std::string dir(cacheDirEnv);
                while (dir.size() > 1 && dir.back() == '/') {
                    dir.pop_back();
                }
                std::string mkErr;
                if (ensureDirRecursive(dir, mkErr)) {
                    g_cache_dir = std::move(dir);
                    g_cache_enabled = true;
                } else {
                    g_last_error = mkErr;
                }
            }
        }

        return 1;
    } catch (const std::exception &ex) {
        try {
            g_last_error = (ex.what() && *ex.what()) ? ex.what() : "exception in initialiseModule";
        } catch (...) {
        }
    } catch (...) {
        try {
            g_last_error = "Unhandled C++ exception in initialiseModule";
        } catch (...) {
        }
    }
    if (g_fatal_handler_installed) {
        llvm::remove_fatal_error_handler();
        g_fatal_handler_installed = false;
    }
    g_vm_iface = nullptr;
    g_vm_abi_version = 0U;
    return 0;
}

ORC_EXPORT(sqInt)
shutdownModule(void) {
    try {
        /* Join background compiler thread first before touching g_units / g_jit. */
        shutdownAsyncWorker();
        registerVMExitHook(false);

        if (g_vm_iface) {
            if (g_vm_abi_version >= LLVMIR_ORC_ABI_VERSION_V3 && g_vm_iface->unregister_all_primitives) {
                g_vm_iface->unregister_all_primitives();
            }
            for (UnitRecord &u : g_units) {
                if (u.in_use && !u.retired) {
                    g_vm_iface->retire_unit(u.unit_id);
                    u.live_slot_count = 0U;
                    u.retired = true;
                    u.gen = nextGen(u.gen);
                }
            }
        }
        g_generic_disp_owners.clear();
        tryReclaimRetired();

        bool anyPending = false;
        for (const UnitRecord &u : g_units) {
            if (u.in_use) {
                anyPending = true;
                break;
            }
        }
        if (!anyPending && !g_llvm_poisoned.load(std::memory_order_acquire)) {
            g_custom_extern_trackers.clear();
            g_loaded_libraries.clear();
            g_custom_extern_dylib = nullptr;
            g_host_process_dylib = nullptr;
            g_jit.reset();
            g_jtmb.reset();
            g_units.clear();
            g_allowed_extern_syms.clear();
            g_vm_prim_pop_then_push = nullptr;
        }
        g_slot_handles.clear();
        g_raw_slot_to_entry.clear();
        g_enabled.store(false, std::memory_order_release);
    } catch (const std::exception &ex) {
        try {
            g_last_error = (ex.what() && *ex.what()) ? ex.what() : "exception in shutdownModule";
        } catch (...) {
        }
    } catch (...) {
        try {
            g_last_error = "Unhandled C++ exception in shutdownModule";
        } catch (...) {
        }
    }
    if (g_fatal_handler_installed) {
        llvm::remove_fatal_error_handler();
        g_fatal_handler_installed = false;
    }
    g_vm_iface = nullptr;
    g_vm_abi_version = 0U;
    return 1;
}


/* =========================================================================
 * 14 Named Primitives
 * ========================================================================= */

/* 1. primitiveInfo (0 args) ->
 *    #(abiVersion llvmVersion hostTriple hostCpu hostFeatures enabledBool
 *      pipelineString hotColdSplitBool preserveMostColdHelpersBool
 *      matrixIntrinsicsSupportedBool uffiCalloutSupportedBool) */
ORC_EXPORT(sqInt)
primitiveInfo(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        tryReclaimRetired();

        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 11);
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(
            0, arr, interpreterProxy->integerObjectOf(
                static_cast<sqInt>(g_vm_abi_version ? g_vm_abi_version : LLVMIR_ORC_ABI_VERSION)));
        interpreterProxy->storePointerofObjectwithValue(
            5, arr, g_enabled.load(std::memory_order_acquire)
                        ? interpreterProxy->trueObject()
                        : interpreterProxy->falseObject());
        interpreterProxy->storePointerofObjectwithValue(
            7, arr, g_hot_cold_split.load(std::memory_order_acquire)
                        ? interpreterProxy->trueObject()
                        : interpreterProxy->falseObject());
        interpreterProxy->storePointerofObjectwithValue(
            8, arr, g_preserve_most_cold_helpers
                        ? interpreterProxy->trueObject()
                        : interpreterProxy->falseObject());
        interpreterProxy->storePointerofObjectwithValue(
            9, arr, interpreterProxy->trueObject());
        interpreterProxy->storePointerofObjectwithValue(
            10, arr, hasVmInterfaceSymbol("llvmir_ffi_enter")
                        ? interpreterProxy->trueObject()
                        : interpreterProxy->falseObject());

        interpreterProxy->pushRemappableOop(arr);
        sqInt llvmVer = makeByteString(LLVMORC_LLVM_VERSION, std::strlen(LLVMORC_LLVM_VERSION));
        arr = interpreterProxy->popRemappableOop();
        if (!llvmVer) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(1, arr, llvmVer);

        interpreterProxy->pushRemappableOop(arr);
        sqInt triple = makeByteString(g_host_triple);
        arr = interpreterProxy->popRemappableOop();
        if (!triple) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(2, arr, triple);

        interpreterProxy->pushRemappableOop(arr);
        sqInt cpu = makeByteString(g_host_cpu);
        arr = interpreterProxy->popRemappableOop();
        if (!cpu) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(3, arr, cpu);

        interpreterProxy->pushRemappableOop(arr);
        sqInt features = makeByteString(g_host_features_str);
        arr = interpreterProxy->popRemappableOop();
        if (!features) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(4, arr, features);

        const char *pipeName = pipelineModeName(static_cast<OrcPipelineMode>(
            g_pipeline_mode.load(std::memory_order_acquire)));
        interpreterProxy->pushRemappableOop(arr);
        sqInt pipeStr = makeByteString(pipeName, std::strlen(pipeName));
        arr = interpreterProxy->popRemappableOop();
        if (!pipeStr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(6, arr, pipeStr);

        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitiveInfo);

/* 2. primitiveVMLayout (0 args) -> #(layoutIntsArray symbolNamesArray) */
ORC_EXPORT(sqInt)
primitiveVMLayout(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }
        tryReclaimRetired();

        g_vm_iface->get_layout(&g_layout);

        const uint64_t fields[33] = {
            g_layout.abi_version,
            g_layout.ptr_size,
            g_layout.has_jit,
            g_layout.has_aot,
            g_layout.layout_hash,
            g_layout.hot_state_size,
            g_layout.aot_entry_size,
            g_layout.aot_slot_size,
            g_layout.off_stackLimitPtr,
            g_layout.off_nilObj,
            g_layout.off_falseObj,
            g_layout.off_trueObj,
            g_layout.off_methodCache,
            g_layout.off_classTableFirstPage,
            g_layout.off_out_ip,
            g_layout.off_out_sp,
            g_layout.off_out_fp,
            g_layout.off_out_method,
            g_layout.off_out_tos,
            g_layout.off_aotOutEntry,
            g_layout.off_aotEpochPtr,
            g_layout.off_aotOutPc,
            g_layout.off_aotArrayClassIdx,
            g_layout.off_aotByteArrayClassIdx,
            g_layout.off_aotByteStringClassIdx,
            g_layout.off_aotFloat32ArrayClassIdx,
            g_layout.off_aotFloat64ArrayClassIdx,
            g_layout.off_aotWordArrayClassIdx,
            g_layout.off_aotFastFlagsPtr,
            g_layout.off_aotSelFlagsPtr,
            g_layout.off_aotInt32ArrayClassIdx,
            g_layout.aot_bailout_sentinel,
            g_layout.aot_max_depth
        };

        sqInt outer = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 2);
        if (!outer) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        interpreterProxy->pushRemappableOop(outer);
        sqInt layoutArr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 33);
        outer = interpreterProxy->popRemappableOop();
        if (!layoutArr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(0, outer, layoutArr);

        interpreterProxy->pushRemappableOop(outer);
        sqInt symArr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), static_cast<sqInt>(g_vm_iface->num_symbols));
        outer = interpreterProxy->popRemappableOop();
        if (!symArr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(1, outer, symArr);

        for (sqInt i = 0; i < 33; i++) {
            interpreterProxy->pushRemappableOop(outer);
            sqInt v = makeUInt64(fields[i]);
            outer = interpreterProxy->popRemappableOop();
            if (!v) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            layoutArr = interpreterProxy->fetchPointerofObject(0, outer);
            interpreterProxy->storePointerofObjectwithValue(i, layoutArr, v);
        }

        for (uint32_t i = 0; i < g_vm_iface->num_symbols; i++) {
            const char *sname = g_vm_iface->symbols[i].name ? g_vm_iface->symbols[i].name : "";
            interpreterProxy->pushRemappableOop(outer);
            sqInt s = makeByteString(sname, std::strlen(sname));
            outer = interpreterProxy->popRemappableOop();
            if (!s) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            symArr = interpreterProxy->fetchPointerofObject(1, outer);
            interpreterProxy->storePointerofObjectwithValue(static_cast<sqInt>(i), symArr, s);
        }

        return interpreterProxy->methodReturnValue(outer);
    });
}
ORC_ACCESSOR_DEPTH(primitiveVMLayout);

/* 3. primitiveEnable (1 arg: bool) -> bool */
ORC_EXPORT(sqInt)
primitiveEnable(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        tryReclaimRetired();

        sqInt arg = interpreterProxy->stackValue(0);
        if (arg != interpreterProxy->trueObject() && arg != interpreterProxy->falseObject()) {
            return failWith(PrimErrBadArgument, "primitiveEnable expects a Boolean");
        }
        bool wantEnable = (arg == interpreterProxy->trueObject());
        if (wantEnable && g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }
        g_enabled.store(wantEnable, std::memory_order_release);
        return interpreterProxy->methodReturnBool(wantEnable ? 1 : 0);
    });
}
ORC_ACCESSOR_DEPTH(primitiveEnable);

/* 4. primitiveCompile (3 args: irString, nameString, optLevel) -> unitHandle */
ORC_EXPORT(sqInt)
primitiveCompile(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        return compileModuleImpl(/*isBitcode=*/false);
    });
}
ORC_ACCESSOR_DEPTH(primitiveCompile);

/* 5. primitiveCompileBitcode (3 args: bcBytes, nameString, optLevel) -> unitHandle */
ORC_EXPORT(sqInt)
primitiveCompileBitcode(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        return compileModuleImpl(/*isBitcode=*/true);
    });
}
ORC_ACCESSOR_DEPTH(primitiveCompileBitcode);

/* 6. primitiveLastError (0 args) -> ByteString */
ORC_EXPORT(sqInt)
primitiveLastError(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        sqInt str = makeByteString(g_last_error);
        if (!str) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        return interpreterProxy->methodReturnValue(str);
    });
}
ORC_ACCESSOR_DEPTH(primitiveLastError);

/* 7. primitiveRegister (4 args: unitHandle, entryIdx, aCompiledMethod, flags) -> slotHandle */
ORC_EXPORT(sqInt)
primitiveRegister(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();

        if (interpreterProxy->methodArgumentCount() != 4) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }

        sqInt unitHandleOop = interpreterProxy->stackValue(3);
        sqInt entryIdxOop   = interpreterProxy->stackValue(2);
        sqInt methodOop     = interpreterProxy->stackValue(1);
        sqInt flagsOop      = interpreterProxy->stackValue(0);

        if (!interpreterProxy->isIntegerObject(unitHandleOop)
         || !interpreterProxy->isIntegerObject(entryIdxOop)
         || !interpreterProxy->isIntegerObject(flagsOop)
         || interpreterProxy->isImmediate(methodOop)) {
            return failWith(PrimErrBadArgument, "invalid arguments to primitiveRegister");
        }

        uint32_t unitIdx = 0;
        uint16_t unitGen = 0;
        if (!unpackHandle(static_cast<int64_t>(interpreterProxy->integerValueOf(unitHandleOop)),
                          HANDLE_UNIT, unitIdx, unitGen)) {
            return failWithCurrent(PrimErrBadArgument);
        }
        if (unitIdx >= g_units.size()
         || !g_units[unitIdx].in_use
         || g_units[unitIdx].retired
         || g_units[unitIdx].gen != unitGen) {
            return failWith(PrimErrBadArgument, "invalid or retired unit handle");
        }

        UnitRecord &unit = g_units[unitIdx];
        if (unit.is_primitive || unit.is_generic_dispatcher) {
            return failWith(PrimErrBadArgument,
                            "primitive/generic-dispatcher units cannot be registered as method AOT slots");
        }
        sqInt entryIdx = interpreterProxy->integerValueOf(entryIdxOop);
        if (entryIdx < 0 || static_cast<size_t>(entryIdx) >= unit.entries.size()) {
            return failWith(PrimErrBadIndex, "entryIdx out of bounds for unit");
        }
        sqInt flagsVal = interpreterProxy->integerValueOf(flagsOop);
        if (flagsVal < 0 || static_cast<uint64_t>(flagsVal) > 0xFFFFFFFFULL) {
            return failWith(PrimErrBadArgument, "flags must be a non-negative 32-bit integer");
        }

        const UnitEntry &entry = unit.entries[static_cast<size_t>(entryIdx)];

        LLVMIRAotMethodKey key = {};
        int keyOk = g_vm_iface->compute_method_key(static_cast<uintptr_t>(methodOop), &key);
        if (!keyOk) {
            return failWith(PrimErrBadArgument,
                            "compute_method_key failed (argument is not a valid CompiledMethod)");
        }

        if (key.header_oop != entry.header_oop
         || key.hash != entry.hash
         || key.bc_len != entry.bc_len) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "method key mismatch for '%s': expected (hdr=0x%016llx hash=0x%016llx len=%u) "
                          "got (hdr=0x%016llx hash=0x%016llx len=%u)",
                          entry.fn_name.c_str(),
                          static_cast<unsigned long long>(entry.header_oop),
                          static_cast<unsigned long long>(entry.hash),
                          entry.bc_len,
                          static_cast<unsigned long long>(key.header_oop),
                          static_cast<unsigned long long>(key.hash),
                          key.bc_len);
            return failWith(PrimErrBadArgument, buf);
        }

        uint32_t regFlags = static_cast<uint32_t>(flagsVal);
        if (unit.is_speculative) {
            if (g_vm_abi_version < 2U) {
                return failWith(PrimErrUnsupported,
                                "speculative ORC units require VM ORC ABI >= 2");
            }
            uint64_t curEpoch = g_vm_iface->get_aot_epoch();
            if (unit.spec_epoch != curEpoch) {
                char buf[192];
                std::snprintf(buf, sizeof(buf),
                              "speculative unit epoch stale (compiled at %llu, current %llu)",
                              static_cast<unsigned long long>(unit.spec_epoch),
                              static_cast<unsigned long long>(curEpoch));
                return failWith(PrimErrNoModification, buf);
            }
            regFlags |= LLVMIR_AOT_FLAG_SPECULATIVE;
        } else {
            regFlags &= ~static_cast<uint32_t>(LLVMIR_AOT_FLAG_SPECULATIVE);
        }
        if (unit.is_uffi) {
            regFlags |= LLVMIR_AOT_FLAG_LIT_KEYED;
        }

        int32_t displacedSlot = -1;
        int32_t rawSlot = g_vm_iface->register_entry(
            static_cast<uintptr_t>(methodOop),
            regFlags,
            entry.fn_ptr,
            entry.e0_ptr,
            unit.unit_id,
            &displacedSlot);
        if (rawSlot < 0) {
            if (rawSlot == LLVMIR_ORC_ERR_SLOTS_EXHAUSTED) {
                return failWith(PrimErrNoMemory,
                                "VM AOT slot table exhausted (all 65536 slots in use)");
            }
            if (rawSlot == LLVMIR_ORC_ERR_OOM) {
                return failWith(PrimErrNoMemory, "VM register_entry out of memory");
            }
            return failWith(PrimErrGenericFailure,
                            "VM register_entry failed (rc=" + std::to_string(rawSlot) + ")");
        }

        /* M1: Invalidate displaced LIVE slot handle & decrement old unit's live count. */
        bool displacedSameUnit = false;
        bool needReclaim = false;
        if (displacedSlot >= 0) {
            auto it = g_raw_slot_to_entry.find(displacedSlot);
            if (it != g_raw_slot_to_entry.end()) {
                RawSlotEntryRef oldRef = it->second;
                g_raw_slot_to_entry.erase(it);
                if (oldRef.slot_handle_idx < g_slot_handles.size()) {
                    SlotHandleRecord &oldRec = g_slot_handles[oldRef.slot_handle_idx];
                    if (oldRec.in_use && oldRec.raw_slot == displacedSlot) {
                        oldRec.in_use = false;
                        oldRec.raw_slot = -1;
                        oldRec.gen = nextGen(oldRec.gen);
                    }
                }
                if (oldRef.unit_idx < g_units.size()) {
                    UnitRecord &oldUnit = g_units[oldRef.unit_idx];
                    if (oldUnit.in_use && oldUnit.unit_id == oldRef.unit_id) {
                        if (oldUnit.live_slot_count > 0U) {
                            oldUnit.live_slot_count--;
                        }
                        if (oldRef.unit_idx == unitIdx) {
                            displacedSameUnit = true;
                        } else if (!oldUnit.retired && oldUnit.live_slot_count == 0U) {
                            oldUnit.retired = true;
                            oldUnit.gen = nextGen(oldUnit.gen);
                            needReclaim = true;
                        }
                    }
                }
            }
        }

        uint32_t slotHIdx = static_cast<uint32_t>(g_slot_handles.size());
        for (uint32_t i = 0; i < g_slot_handles.size(); i++) {
            if (!g_slot_handles[i].in_use) {
                slotHIdx = i;
                break;
            }
        }
        if (slotHIdx == g_slot_handles.size()) {
            if (g_slot_handles.size() >= 0xFFFFFFU) {
                g_vm_iface->retire_slot(rawSlot);
                if (displacedSameUnit && !unit.retired && unit.live_slot_count == 0U) {
                    unit.retired = true;
                    unit.gen = nextGen(unit.gen);
                    needReclaim = true;
                }
                if (needReclaim) {
                    tryReclaimRetired();
                }
                return failWith(PrimErrNoMemory, "slot handle table exhausted");
            }
            g_slot_handles.emplace_back();
        }

        SlotHandleRecord &srec = g_slot_handles[slotHIdx];
        srec.in_use = true;
        srec.gen = nextGen(srec.gen);
        srec.raw_slot = rawSlot;
        srec.unit_idx = unitIdx;
        srec.unit_id = unit.unit_id;
        srec.entry_idx = static_cast<uint32_t>(entryIdx);

        g_raw_slot_to_entry[rawSlot] = RawSlotEntryRef{
            unitIdx, unit.unit_id, static_cast<uint32_t>(entryIdx), slotHIdx
        };
        unit.live_slot_count++;

        if (needReclaim) {
            tryReclaimRetired();
        }

        g_last_error.clear();
        int64_t handle = packHandle(g_session_id, srec.gen, slotHIdx, HANDLE_SLOT);
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(handle));
    });
}
ORC_ACCESSOR_DEPTH(primitiveRegister);

/* 8. primitiveRetireSlot (1 arg: slotHandle) -> bool */
ORC_EXPORT(sqInt)
primitiveRetireSlot(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }

        sqInt hOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(hOop)) {
            return failWith(PrimErrBadArgument, "slotHandle must be a SmallInteger");
        }

        uint32_t slotHIdx = 0;
        uint16_t slotGen = 0;
        if (!unpackHandle(static_cast<int64_t>(interpreterProxy->integerValueOf(hOop)),
                          HANDLE_SLOT, slotHIdx, slotGen)) {
            return failWithCurrent(PrimErrBadArgument);
        }
        if (slotHIdx >= g_slot_handles.size()) {
            return failWith(PrimErrBadArgument, "slot handle index out of range");
        }
        SlotHandleRecord &srec = g_slot_handles[slotHIdx];
        if (!srec.in_use || srec.gen != slotGen) {
            return failWith(PrimErrBadArgument, "stale or already retired slot handle");
        }

        int32_t rawSlot = srec.raw_slot;
        uint32_t unitIdx = srec.unit_idx;
        uint32_t unitId = srec.unit_id;

        int rc = g_vm_iface->retire_slot(rawSlot);
        if (rc == LLVMIR_ORC_ERR_STATIC_SLOT) {
            return failWith(PrimErrBadArgument, "Cannot retire static AOT slot");
        }
        if (rc < 0) {
            return failWith(PrimErrBadArgument,
                            "VM retire_slot failed (rc=" + std::to_string(rc) + ")");
        }

        /* M2 + M3: rc == 1 (newly retired) or rc == 0 (already retired):
         * invalidate handle, decrement unit live count, auto-retire unit at 0. */
        g_raw_slot_to_entry.erase(rawSlot);
        srec.in_use = false;
        srec.raw_slot = -1;
        srec.gen = nextGen(srec.gen);

        if (unitIdx < g_units.size()) {
            UnitRecord &unit = g_units[unitIdx];
            if (unit.in_use && unit.unit_id == unitId) {
                if (unit.live_slot_count > 0U) {
                    unit.live_slot_count--;
                }
                if (!unit.retired && unit.live_slot_count == 0U) {
                    unit.retired = true;
                    unit.gen = nextGen(unit.gen);
                }
            }
        }

        tryReclaimRetired();
        g_last_error.clear();
        return interpreterProxy->methodReturnBool(rc == 1 ? 1 : 0);
    });
}
ORC_ACCESSOR_DEPTH(primitiveRetireSlot);

/* 9. primitiveRetireUnit (1 arg: unitHandle) -> SmallInteger (count of slots retired) */
ORC_EXPORT(sqInt)
primitiveRetireUnit(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }

        sqInt hOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(hOop)) {
            return failWith(PrimErrBadArgument, "unitHandle must be a SmallInteger");
        }

        uint32_t unitIdx = 0;
        uint16_t unitGen = 0;
        if (!unpackHandle(static_cast<int64_t>(interpreterProxy->integerValueOf(hOop)),
                          HANDLE_UNIT, unitIdx, unitGen)) {
            return failWithCurrent(PrimErrBadArgument);
        }
        if (unitIdx >= g_units.size()) {
            return failWith(PrimErrBadArgument, "unit handle index out of range");
        }
        UnitRecord &unit = g_units[unitIdx];
        if (!unit.in_use || unit.retired || unit.gen != unitGen) {
            return failWith(PrimErrBadArgument, "invalid, stale, or already retired unit handle");
        }

        uint32_t unitId = unit.unit_id;
        int32_t retiredSlots = g_vm_iface->retire_unit(unitId);
        if (retiredSlots < 0) {
            return failWith(PrimErrGenericFailure,
                            "VM retire_unit failed (rc=" + std::to_string(retiredSlots) + ")");
        }

        for (SlotHandleRecord &srec : g_slot_handles) {
            if (srec.in_use && srec.unit_id == unitId) {
                g_raw_slot_to_entry.erase(srec.raw_slot);
                srec.in_use = false;
                srec.raw_slot = -1;
                srec.gen = nextGen(srec.gen);
            }
        }
        for (auto it = g_generic_disp_owners.begin(); it != g_generic_disp_owners.end(); ) {
            if (it->second.second == unitId) {
                it = g_generic_disp_owners.erase(it);
            } else {
                ++it;
            }
        }

        unit.live_slot_count = 0U;
        unit.retired = true;
        unit.gen = nextGen(unit.gen);

        tryReclaimRetired();

        g_last_error.clear();
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(retiredSlots));
    });
}
ORC_ACCESSOR_DEPTH(primitiveRetireUnit);

/* 10. primitiveReclaim (0 args) -> SmallInteger (count of retired units freed) */
ORC_EXPORT(sqInt)
primitiveReclaim(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        uint32_t freed = tryReclaimRetired();
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(freed));
    });
}
ORC_ACCESSOR_DEPTH(primitiveReclaim);

/* 11. primitiveSlotFor (1 arg: aCompiledMethod) -> SmallInteger raw slot index or nil */
ORC_EXPORT(sqInt)
primitiveSlotFor(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }

        sqInt methodOop = interpreterProxy->stackValue(0);
        if (interpreterProxy->isImmediate(methodOop)) {
            return interpreterProxy->methodReturnValue(interpreterProxy->nilObject());
        }
        int32_t slot = g_vm_iface->slot_for_method(static_cast<uintptr_t>(methodOop));
        if (slot < 0) {
            return interpreterProxy->methodReturnValue(interpreterProxy->nilObject());
        }
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(slot));
    });
}
ORC_ACCESSOR_DEPTH(primitiveSlotFor);

/* 12. primitiveSlotStats (1 arg: slotHandleOrRawIndex) ->
 *     #(state unitId flags bcLen hits hashHex headerHex) */
ORC_EXPORT(sqInt)
primitiveSlotStats(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }

        sqInt argOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(argOop)) {
            return failWith(PrimErrBadArgument, "slot handle or raw index must be a SmallInteger");
        }
        int64_t val = static_cast<int64_t>(interpreterProxy->integerValueOf(argOop));
        if (val < 0) {
            return failWith(PrimErrBadArgument, "slot index must be non-negative");
        }

        int32_t rawSlot = -1;
        if ((static_cast<uint64_t>(val) >> 44) != 0ULL) {
            /* Packed handle. */
            uint32_t slotHIdx = 0;
            uint16_t slotGen = 0;
            if (!unpackHandle(val, HANDLE_SLOT, slotHIdx, slotGen)) {
                return failWithCurrent(PrimErrBadArgument);
            }
            if (slotHIdx >= g_slot_handles.size()
             || !g_slot_handles[slotHIdx].in_use
             || g_slot_handles[slotHIdx].gen != slotGen) {
                return failWith(PrimErrBadArgument, "invalid or retired slot handle");
            }
            rawSlot = g_slot_handles[slotHIdx].raw_slot;
        } else {
            if (val > 0x7FFFFFFFLL) {
                return failWith(PrimErrBadIndex, "raw slot index out of range");
            }
            rawSlot = static_cast<int32_t>(val);
        }

        LLVMIRAotSlotStats st = {};
        int ok = g_vm_iface->slot_stats(rawSlot, &st);
        if (!ok) {
            return failWith(PrimErrBadIndex,
                            "slot_stats failed for slot " + std::to_string(rawSlot));
        }

        uint64_t hits = st.hits;
        if (st.state == LLVMIR_AOT_SLOT_LIVE) {
            auto it = g_raw_slot_to_entry.find(rawSlot);
            if (it != g_raw_slot_to_entry.end()) {
                const RawSlotEntryRef &ref = it->second;
                if (ref.unit_idx < g_units.size()) {
                    const UnitRecord &u = g_units[ref.unit_idx];
                    if (u.in_use && u.unit_id == st.unit_id && u.counters
                     && ref.entry_idx < u.counters->num_entries) {
                        hits = std::max(hits, u.counters->hits[ref.entry_idx]);
                    }
                }
            }
        }

        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 7);
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        interpreterProxy->storePointerofObjectwithValue(
            0, arr, interpreterProxy->integerObjectOf(static_cast<sqInt>(st.state)));
        interpreterProxy->storePointerofObjectwithValue(
            1, arr, interpreterProxy->integerObjectOf(static_cast<sqInt>(st.unit_id)));
        interpreterProxy->storePointerofObjectwithValue(
            2, arr, interpreterProxy->integerObjectOf(static_cast<sqInt>(st.flags)));
        interpreterProxy->storePointerofObjectwithValue(
            3, arr, interpreterProxy->integerObjectOf(static_cast<sqInt>(st.bc_len)));

        interpreterProxy->pushRemappableOop(arr);
        sqInt hitsOop = makeUInt64(hits);
        arr = interpreterProxy->popRemappableOop();
        if (!hitsOop) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(4, arr, hitsOop);

        interpreterProxy->pushRemappableOop(arr);
        sqInt hashHex = makeHex64String(st.hash);
        arr = interpreterProxy->popRemappableOop();
        if (!hashHex) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(5, arr, hashHex);

        interpreterProxy->pushRemappableOop(arr);
        sqInt headerHex = makeHex64String(st.header_oop);
        arr = interpreterProxy->popRemappableOop();
        if (!headerHex) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(6, arr, headerHex);

        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitiveSlotStats);

/* 13. primitiveRegistryStats (0 args) ->
 *     #(staticCount liveCount retiredCount totalSlots htabSize maxBcLen
 *       aotEpoch totalMatches activeUnits retiredPendingUnits) */
ORC_EXPORT(sqInt)
primitiveRegistryStats(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }

        LLVMIRAotRegistryStats rs = {};
        g_vm_iface->registry_stats(&rs);

        uint64_t activeUnits = 0;
        uint64_t retiredPendingUnits = 0;
        for (const UnitRecord &u : g_units) {
            if (!u.in_use) continue;
            if (u.retired) {
                if (!u.reclaimed) retiredPendingUnits++;
            } else {
                activeUnits++;
            }
        }

        const uint64_t vals[10] = {
            rs.static_count,
            rs.live_count,
            rs.retired_count,
            rs.total_slots,
            rs.htab_size,
            rs.max_bclen,
            rs.aot_epoch,
            rs.total_matches,
            activeUnits,
            retiredPendingUnits
        };

        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 10);
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        for (sqInt i = 0; i < 10; i++) {
            interpreterProxy->pushRemappableOop(arr);
            sqInt v = makeUInt64(vals[i]);
            arr = interpreterProxy->popRemappableOop();
            if (!v) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(i, arr, v);
        }
        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitiveRegistryStats);

/* 14. primitiveSetOption (2 args: keyString, value) -> bool */
ORC_EXPORT(sqInt)
primitiveSetOption(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 2) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }
        tryReclaimRetired();

        sqInt keyOop = interpreterProxy->stackValue(1);
        sqInt valOop = interpreterProxy->stackValue(0);

        std::string key;
        if (!extractBytes(keyOop, key)) {
            return failWith(PrimErrBadArgument, "option key must be a String");
        }

        if (key == "cacheDir") {
            if (valOop == interpreterProxy->falseObject()
             || valOop == interpreterProxy->nilObject()) {
                std::lock_guard<std::mutex> lk(g_cache_mutex);
                g_cache_enabled = false;
                g_cache_dir.clear();
                g_last_error.clear();
                return interpreterProxy->methodReturnBool(1);
            }
            std::string dir;
            if (!extractBytes(valOop, dir)) {
                return failWith(PrimErrBadArgument, "cacheDir value must be a String");
            }
            if (dir.empty()) {
                std::lock_guard<std::mutex> lk(g_cache_mutex);
                g_cache_enabled = false;
                g_cache_dir.clear();
                g_last_error.clear();
                return interpreterProxy->methodReturnBool(1);
            }
            while (dir.size() > 1 && dir.back() == '/') {
                dir.pop_back();
            }
            std::string mkErr;
            if (!ensureDirRecursive(dir, mkErr)) {
                return failWith(PrimErrGenericFailure, mkErr);
            }
            {
                std::lock_guard<std::mutex> lk(g_cache_mutex);
                g_cache_dir = std::move(dir);
                g_cache_enabled = true;
            }
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }

        if (key == "pipeline") {
            std::string modeStr;
            if (!extractBytes(valOop, modeStr)) {
                return failWith(PrimErrBadArgument,
                                "pipeline value must be a String ('spur64' or 'default')");
            }
            for (char &c : modeStr) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (modeStr == "spur64") {
                g_pipeline_mode.store(static_cast<uint8_t>(OrcPipelineMode::Spur64),
                                      std::memory_order_release);
            } else if (modeStr == "default") {
                g_pipeline_mode.store(static_cast<uint8_t>(OrcPipelineMode::Default),
                                      std::memory_order_release);
            } else {
                return failWith(PrimErrBadArgument,
                                "unknown pipeline mode: '" + modeStr + "' (expected 'spur64' or 'default')");
            }
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }

        int64_t val = 0;
        if (valOop == interpreterProxy->trueObject()) {
            val = 1;
        } else if (valOop == interpreterProxy->falseObject()) {
            val = 0;
        } else if (interpreterProxy->isIntegerObject(valOop)) {
            val = static_cast<int64_t>(interpreterProxy->integerValueOf(valOop));
        } else {
            return failWith(PrimErrBadArgument, "option value must be a Boolean or SmallInteger");
        }

        if (key == "forceBailEveryPc") {
            int ok = g_vm_iface->set_option(LLVMIR_ORC_OPT_FORCE_BAIL_EVERY_PC, val);
            if (!ok) {
                return failWith(PrimErrGenericFailure,
                                "VM set_option(forceBailEveryPc) failed");
            }
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (key == "verifyEach") {
            g_verify_each = (val != 0);
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (key == "dumpObj") {
            g_dump_obj = (val != 0);
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (key == "cacheMaxMB") {
            if (!interpreterProxy->isIntegerObject(valOop) || val < 1) {
                return failWith(PrimErrBadArgument, "cacheMaxMB must be a SmallInteger >= 1");
            }
            uint64_t cappedMb = static_cast<uint64_t>(std::min<int64_t>(val, 1048576LL));
            {
                std::lock_guard<std::mutex> lk(g_cache_mutex);
                g_cache_max_bytes = cappedMb * 1024ULL * 1024ULL;
            }
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (key == "perf") {
            if (g_jit != nullptr) {
                return failWith(PrimErrNoModification,
                                "option 'perf' must be set before first JIT compilation");
            }
            g_enable_perf.store(val != 0, std::memory_order_relaxed);
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (key == "gdb") {
            if (g_jit != nullptr) {
                return failWith(PrimErrNoModification,
                                "option 'gdb' must be set before first JIT compilation");
            }
            g_enable_gdb.store(val != 0, std::memory_order_relaxed);
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (key == "hotColdSplit") {
            g_hot_cold_split.store(val != 0, std::memory_order_release);
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }

        return failWith(PrimErrBadArgument, "unknown option: " + key);
    });
}
ORC_ACCESSOR_DEPTH(primitiveSetOption);

/* 15. primitiveCompileAsync (4 args: irString, nameString, optLevel, semaIndex) -> jobHandle */
ORC_EXPORT(sqInt)
primitiveCompileAsync(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();

        if (interpreterProxy->methodArgumentCount() != 4) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }

        sqInt irOop   = interpreterProxy->stackValue(3);
        sqInt nameOop = interpreterProxy->stackValue(2);
        sqInt optOop  = interpreterProxy->stackValue(1);
        sqInt semaOop = interpreterProxy->stackValue(0);

        std::string srcBytes, unitName;
        if (!extractBytes(irOop, srcBytes) || !extractBytes(nameOop, unitName)) {
            return failWith(PrimErrBadArgument, "source and name must be byte objects");
        }
        if (!interpreterProxy->isIntegerObject(optOop)) {
            return failWith(PrimErrBadArgument, "optLevel must be a SmallInteger (0..3)");
        }
        sqInt optLevel = interpreterProxy->integerValueOf(optOop);
        if (optLevel < 0 || optLevel > 3) {
            return failWith(PrimErrBadArgument, "optLevel must be in range 0..3");
        }
        if (!interpreterProxy->isIntegerObject(semaOop)) {
            return failWith(PrimErrBadArgument, "semaIndex must be a non-negative SmallInteger");
        }
        sqInt semaIndex = interpreterProxy->integerValueOf(semaOop);
        if (semaIndex < 0) {
            return failWith(PrimErrBadArgument, "semaIndex must be >= 0");
        }
        if (unitName.empty()) {
            unitName = "orc_unit";
        }

        if (!ensureJIT()) {
            return failWithCurrent(PrimErrGenericFailure);
        }

        CompileEnvSnapshot env = captureCompileEnv();

        int64_t handle = 0;
        {
            std::lock_guard<std::mutex> lk(g_async_mutex);
            if (g_async_shutdown || g_async_exiting.load(std::memory_order_acquire)) {
                return failWith(PrimErrNoModification, "LLVMOrcPlugin async worker is shutting down");
            }

            /* Prefer a FREE slot; if all 64 slots are non-FREE, recycle the oldest
             * unpolled CANCELLED slot (which holds zero payload bytes). */
            uint32_t slotIdx = static_cast<uint32_t>(kMaxAsyncJobs);
            uint32_t oldestCancelledIdx = static_cast<uint32_t>(kMaxAsyncJobs);
            uint64_t oldestCancelledSeq = UINT64_MAX;
            for (uint32_t i = 0; i < static_cast<uint32_t>(kMaxAsyncJobs); i++) {
                if (g_async_jobs[i].status == AsyncJobStatus::FREE) {
                    slotIdx = i;
                    break;
                }
                if (g_async_jobs[i].status == AsyncJobStatus::CANCELLED
                 && g_async_jobs[i].cancel_seq < oldestCancelledSeq) {
                    oldestCancelledSeq = g_async_jobs[i].cancel_seq;
                    oldestCancelledIdx = i;
                }
            }
            if (slotIdx == kMaxAsyncJobs) {
                if (oldestCancelledIdx != kMaxAsyncJobs) {
                    slotIdx = oldestCancelledIdx;
                } else {
                    return failWith(PrimErrLimitExceeded,
                                    "async compile queue full (max 64 live jobs)");
                }
            }

            if (!g_async_worker_started) {
                g_async_shutdown = false;
                std::call_once(g_async_atexit_once, [] {
                    std::atexit(orcAtExitStopAsyncWorker);
                });
                pthread_attr_t attr;
                int attrRc = pthread_attr_init(&attr);
                if (attrRc != 0) {
                    return failWith(PrimErrNoMemory,
                                    std::string("pthread_attr_init failed: ") + std::strerror(attrRc));
                }
                size_t stackSize = 8U * 1024U * 1024U;
#ifdef PTHREAD_STACK_MIN
                long sysMinStack = static_cast<long>(PTHREAD_STACK_MIN);
                if (sysMinStack > 0) {
                    stackSize = std::max<size_t>(stackSize, static_cast<size_t>(sysMinStack));
                }
#endif
                int stackRc = pthread_attr_setstacksize(&attr, stackSize);
                if (stackRc != 0) {
                    pthread_attr_destroy(&attr);
                    return failWith(PrimErrGenericFailure,
                                    std::string("pthread_attr_setstacksize failed: ") + std::strerror(stackRc));
                }
                g_async_worker_pid = getpid();
                g_async_worker_alive.store(true, std::memory_order_release);
                int createRc = pthread_create(&g_async_worker, &attr, asyncWorkerThreadMain, nullptr);
                pthread_attr_destroy(&attr);
                if (createRc != 0) {
                    g_async_worker_alive.store(false, std::memory_order_release);
                    return failWith(PrimErrNoMemory,
                                    std::string("pthread_create failed: ") + std::strerror(createRc));
                }
                g_async_worker_started = true;
            }

            AsyncJobRecord &job = g_async_jobs[slotIdx];
            job.status = AsyncJobStatus::QUEUED;
            job.gen = nextGen(job.gen);
            job.cancel_requested = false;
            job.polled_cancelled = false;
            job.is_bitcode = false;
            job.opt_level = static_cast<int>(optLevel);
            job.sema_index = semaIndex;
            job.cancel_seq = 0;
            job.src_bytes = std::move(srcBytes);
            job.unit_name = std::move(unitName);
            job.env = std::move(env);
            job.result = CompiledObjectResult{};

            g_async_queue.push_back(slotIdx);
            handle = packHandle(g_session_id, job.gen, slotIdx, HANDLE_JOB);
        }

        g_async_cv.notify_one();
        g_last_error.clear();
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(handle));
    });
}
ORC_ACCESSOR_DEPTH(primitiveCompileAsync);

/* 16. primitivePollAsync (1 arg: jobHandle) ->
 *     #(statusCode unitHandleOrNil errorStringOrNil cacheHitBool) */
ORC_EXPORT(sqInt)
primitivePollAsync(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();

        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        sqInt hOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(hOop)) {
            return failWith(PrimErrBadArgument, "jobHandle must be a SmallInteger");
        }

        uint32_t jobIdx = 0;
        uint16_t jobGen = 0;
        if (!unpackHandle(static_cast<int64_t>(interpreterProxy->integerValueOf(hOop)),
                          HANDLE_JOB, jobIdx, jobGen)) {
            return failWithCurrent(PrimErrBadArgument);
        }
        if (jobIdx >= kMaxAsyncJobs) {
            return failWith(PrimErrBadArgument, "job handle index out of range");
        }

        int statusCode = 0;
        std::string unitName;
        CompiledObjectResult result;
        bool cacheHit = false;
        std::string errorMsg;

        {
            std::lock_guard<std::mutex> lk(g_async_mutex);
            AsyncJobRecord &job = g_async_jobs[jobIdx];
            if (job.status == AsyncJobStatus::FREE || job.gen != jobGen) {
                return failWith(PrimErrBadArgument, "invalid or already consumed job handle");
            }

            switch (job.status) {
                case AsyncJobStatus::QUEUED:
                    if (job.cancel_requested) {
                        statusCode = -2;
                        resetAsyncJobSlot(job, /*bumpGen=*/true);
                    } else {
                        statusCode = 0;
                    }
                    break;

                case AsyncJobStatus::COMPILING:
                    if (job.cancel_requested) {
                        statusCode = -2;
                        job.polled_cancelled = true;
                        job.sema_index = 0;
                        job.gen = nextGen(job.gen);
                    } else {
                        statusCode = 0;
                    }
                    break;

                case AsyncJobStatus::READY:
                    statusCode = 1;
                    unitName = std::move(job.unit_name);
                    result = std::move(job.result);
                    cacheHit = result.cache_hit;
                    resetAsyncJobSlot(job, /*bumpGen=*/true);
                    break;

                case AsyncJobStatus::FAILED:
                    statusCode = -1;
                    errorMsg = std::move(job.result.error_msg);
                    resetAsyncJobSlot(job, /*bumpGen=*/true);
                    break;

                case AsyncJobStatus::CANCELLED:
                    statusCode = -2;
                    resetAsyncJobSlot(job, /*bumpGen=*/true);
                    break;

                case AsyncJobStatus::FREE:
                    return failWith(PrimErrBadArgument, "invalid job handle");
            }
        }

        int64_t unitHandle = 0;
        bool hasUnitHandle = false;
        if (statusCode == 1) {
            std::string matErr;
            sqInt matErrCode = PrimErrGenericFailure;
            if (materializeObjectUnit(unitName, result, unitHandle, matErr, matErrCode)) {
                hasUnitHandle = true;
                g_last_error.clear();
            } else {
                statusCode = -1;
                errorMsg = std::move(matErr);
                g_last_error = errorMsg;
            }
        } else if (statusCode == -1) {
            g_last_error = errorMsg;
        }

        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 4);
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        interpreterProxy->storePointerofObjectwithValue(
            0, arr, interpreterProxy->integerObjectOf(static_cast<sqInt>(statusCode)));
        interpreterProxy->storePointerofObjectwithValue(
            1, arr, hasUnitHandle
                        ? interpreterProxy->integerObjectOf(static_cast<sqInt>(unitHandle))
                        : interpreterProxy->nilObject());
        interpreterProxy->storePointerofObjectwithValue(
            2, arr, interpreterProxy->nilObject());
        interpreterProxy->storePointerofObjectwithValue(
            3, arr, cacheHit ? interpreterProxy->trueObject() : interpreterProxy->falseObject());

        if (statusCode == -1) {
            interpreterProxy->pushRemappableOop(arr);
            sqInt errOop = makeByteString(errorMsg);
            arr = interpreterProxy->popRemappableOop();
            if (!errOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(2, arr, errOop);
        }

        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitivePollAsync);

/* 17. primitiveCancelAsync (1 arg: jobHandle) -> Boolean */
ORC_EXPORT(sqInt)
primitiveCancelAsync(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        sqInt hOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(hOop)) {
            return failWith(PrimErrBadArgument, "jobHandle must be a SmallInteger");
        }

        uint32_t jobIdx = 0;
        uint16_t jobGen = 0;
        if (!unpackHandle(static_cast<int64_t>(interpreterProxy->integerValueOf(hOop)),
                          HANDLE_JOB, jobIdx, jobGen)) {
            return interpreterProxy->methodReturnBool(0);
        }
        if (jobIdx >= kMaxAsyncJobs) {
            return interpreterProxy->methodReturnBool(0);
        }

        bool cancelled = false;
        {
            std::lock_guard<std::mutex> lk(g_async_mutex);
            AsyncJobRecord &job = g_async_jobs[jobIdx];
            if (job.status != AsyncJobStatus::FREE
             && job.status != AsyncJobStatus::CANCELLED
             && !job.cancel_requested
             && job.gen == jobGen) {
                switch (job.status) {
                    case AsyncJobStatus::QUEUED:
                        g_async_queue.erase(
                            std::remove(g_async_queue.begin(), g_async_queue.end(), jobIdx),
                            g_async_queue.end());
                        job.status = AsyncJobStatus::CANCELLED;
                        job.cancel_requested = true;
                        job.cancel_seq = ++g_async_cancel_seq;
                        job.sema_index = 0;
                        job.src_bytes.clear();
                        job.env = CompileEnvSnapshot{};
                        job.result = CompiledObjectResult{};
                        cancelled = true;
                        break;

                    case AsyncJobStatus::COMPILING:
                        /* Worker thread will discard result on completion and never signal. */
                        job.cancel_requested = true;
                        job.sema_index = 0;
                        cancelled = true;
                        break;

                    case AsyncJobStatus::READY:
                    case AsyncJobStatus::FAILED:
                        job.status = AsyncJobStatus::CANCELLED;
                        job.cancel_requested = true;
                        job.cancel_seq = ++g_async_cancel_seq;
                        job.sema_index = 0;
                        job.src_bytes.clear();
                        job.env = CompileEnvSnapshot{};
                        job.result = CompiledObjectResult{};
                        cancelled = true;
                        break;

                    case AsyncJobStatus::CANCELLED:
                    case AsyncJobStatus::FREE:
                        break;
                }
            }
        }

        return interpreterProxy->methodReturnBool(cancelled ? 1 : 0);
    });
}
ORC_ACCESSOR_DEPTH(primitiveCancelAsync);

/* 18. primitiveCacheStats (0 args) ->
 *     #(enabledBool cacheDirString hits misses stores bytesOnDisk entryCount) */
ORC_EXPORT(sqInt)
primitiveCacheStats(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }

        bool enabled = false;
        std::string dir;
        uint64_t hits = 0, misses = 0, stores = 0;
        {
            std::lock_guard<std::mutex> lk(g_cache_mutex);
            enabled = g_cache_enabled && !g_cache_dir.empty();
            dir = g_cache_dir;
            hits = g_cache_hits;
            misses = g_cache_misses;
            stores = g_cache_stores;
        }

        uint64_t bytesOnDisk = 0, entryCount = 0;
        if (enabled) {
            scanCacheDirStats(dir, bytesOnDisk, entryCount);
        }

        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 7);
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        interpreterProxy->storePointerofObjectwithValue(
            0, arr, enabled ? interpreterProxy->trueObject() : interpreterProxy->falseObject());

        interpreterProxy->pushRemappableOop(arr);
        sqInt dirOop = makeByteString(dir);
        arr = interpreterProxy->popRemappableOop();
        if (!dirOop) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(1, arr, dirOop);

        const uint64_t nums[5] = { hits, misses, stores, bytesOnDisk, entryCount };
        for (sqInt i = 0; i < 5; i++) {
            interpreterProxy->pushRemappableOop(arr);
            sqInt v = makeUInt64(nums[i]);
            arr = interpreterProxy->popRemappableOop();
            if (!v) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(2 + i, arr, v);
        }

        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitiveCacheStats);

/* 19. primitiveClearCache (0 args) -> SmallInteger (count of .orcobj files removed) */
ORC_EXPORT(sqInt)
primitiveClearCache(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }

        std::string dir;
        {
            std::lock_guard<std::mutex> lk(g_cache_mutex);
            dir = g_cache_dir;
        }

        uint64_t removed = clearCacheDirFiles(dir);
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(removed));
    });
}
ORC_ACCESSOR_DEPTH(primitiveClearCache);

/* 20. primitiveHotMethods (2 args: maxCount, minScore) ->
 *     Array of #(headerOop hash bcLen hotScore osrCount numPicSites monoPicSites polyPicSites litHash) */
ORC_EXPORT(sqInt)
primitiveHotMethods(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 2) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V2
         || !g_vm_iface->get_hot_methods) {
            return failWith(PrimErrUnsupported,
                            "VM ORC telemetry requires ABI v2 (get_hot_methods unavailable)");
        }

        sqInt maxCountOop = interpreterProxy->stackValue(1);
        sqInt minScoreOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(maxCountOop)
         || !interpreterProxy->isIntegerObject(minScoreOop)) {
            return failWith(PrimErrBadArgument, "maxCount and minScore must be SmallIntegers");
        }
        sqInt rawMaxCount = interpreterProxy->integerValueOf(maxCountOop);
        sqInt rawMinScore = interpreterProxy->integerValueOf(minScoreOop);
        if (rawMaxCount < 0 || rawMinScore < 0) {
            return failWith(PrimErrBadArgument, "maxCount and minScore must be non-negative");
        }

        static constexpr uint32_t kMaxHotMethodsCap = 2048U;
        uint32_t maxCount = (static_cast<uint64_t>(rawMaxCount) > kMaxHotMethodsCap)
            ? kMaxHotMethodsCap
            : static_cast<uint32_t>(rawMaxCount);
        uint32_t minScore = (static_cast<uint64_t>(rawMinScore) > 0xFFFFFFFFULL)
            ? 0xFFFFFFFFU
            : static_cast<uint32_t>(rawMinScore);

        std::vector<LLVMIRHotMethodRecord> records;
        uint32_t count = 0U;
        if (maxCount > 0U) {
            records.resize(maxCount);
            count = g_vm_iface->get_hot_methods(records.data(), maxCount, minScore);
            if (count > maxCount) {
                count = maxCount;
            }
        }

        sqInt outer = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), static_cast<sqInt>(count));
        if (!outer) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        for (uint32_t i = 0U; i < count; i++) {
            const LLVMIRHotMethodRecord &rec = records[i];

            interpreterProxy->pushRemappableOop(outer);
            sqInt row = interpreterProxy->instantiateClassindexableSize(
                interpreterProxy->classArray(), 9);
            outer = interpreterProxy->popRemappableOop();
            if (!row) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(row);
            sqInt hdrOop = makeUInt64(rec.header_oop);
            row = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!hdrOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(0, row, hdrOop);

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(row);
            sqInt hashOop = makeUInt64(rec.hash);
            row = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!hashOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(1, row, hashOop);

            interpreterProxy->storePointerofObjectwithValue(
                2, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(rec.bc_len)));

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(row);
            sqInt scoreOop = makeUInt64(rec.hot_score);
            row = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!scoreOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(3, row, scoreOop);

            interpreterProxy->storePointerofObjectwithValue(
                4, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(rec.osr_count)));
            interpreterProxy->storePointerofObjectwithValue(
                5, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(rec.num_pic_sites)));
            interpreterProxy->storePointerofObjectwithValue(
                6, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(rec.mono_pic_sites)));
            interpreterProxy->storePointerofObjectwithValue(
                7, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(rec.poly_pic_sites)));

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(row);
            sqInt litHashOop = makeUInt64(rec.lit_hash);
            row = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!litHashOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(8, row, litHashOop);

            interpreterProxy->storePointerofObjectwithValue(
                static_cast<sqInt>(i), outer, row);
        }

        return interpreterProxy->methodReturnValue(outer);
    });
}
ORC_ACCESSOR_DEPTH(primitiveHotMethods);

/* 21. primitivePicProfileFor (1 arg: compiledMethodOop) ->
 *     ABI >= 4: #(aotEpoch #( #(bcOff nargs state rcvrClassIdx calleeHeaderOop calleeHash calleeBcLen calleePrimIdx calleeLitHash arg0ClassIdx arg1ClassIdx picFlags) ... ))
 *     ABI 2..3: #(aotEpoch #( #(bcOff nargs state rcvrClassIdx calleeHeaderOop calleeHash calleeBcLen calleePrimIdx calleeLitHash) ... )) */
ORC_EXPORT(sqInt)
primitivePicProfileFor(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        const bool useV4 = (g_vm_iface != nullptr
                         && g_vm_abi_version >= LLVMIR_ORC_ABI_VERSION
                         && g_vm_iface->get_pic_profile_v4 != nullptr);
        if (!useV4 && (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V2
                    || !g_vm_iface->get_pic_profile)) {
            return failWith(PrimErrUnsupported,
                            "VM ORC telemetry requires ABI v2+ (get_pic_profile unavailable)");
        }

        sqInt methodOop = interpreterProxy->stackValue(0);
        uintptr_t rawMethod = interpreterProxy->isImmediate(methodOop)
            ? static_cast<uintptr_t>(0)
            : static_cast<uintptr_t>(methodOop);

        static constexpr uint32_t kMaxPicSites = 256U;
        std::vector<LLVMIRPicSiteProfileV4> sitesV4;
        std::vector<LLVMIRPicSiteProfile> sitesV2;
        uint64_t aotEpoch = 0ULL;
        uint32_t count = 0U;
        if (useV4) {
            sitesV4.resize(kMaxPicSites);
            count = g_vm_iface->get_pic_profile_v4(
                rawMethod, sitesV4.data(), kMaxPicSites, &aotEpoch);
        } else {
            sitesV2.resize(kMaxPicSites);
            count = g_vm_iface->get_pic_profile(
                rawMethod, sitesV2.data(), kMaxPicSites, &aotEpoch);
        }
        if (count > kMaxPicSites) {
            count = kMaxPicSites;
        }

        sqInt outer = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 2);
        if (!outer) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }

        interpreterProxy->pushRemappableOop(outer);
        sqInt epochOop = makeUInt64(aotEpoch);
        outer = interpreterProxy->popRemappableOop();
        if (!epochOop) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(0, outer, epochOop);

        interpreterProxy->pushRemappableOop(outer);
        sqInt sitesArr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), static_cast<sqInt>(count));
        outer = interpreterProxy->popRemappableOop();
        if (!sitesArr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        interpreterProxy->storePointerofObjectwithValue(1, outer, sitesArr);

        const sqInt rowWidth = useV4 ? 12 : 9;
        for (uint32_t i = 0U; i < count; i++) {
            LLVMIRPicSiteProfileV4 sv4 = {};
            if (useV4) {
                sv4 = sitesV4[i];
            } else {
                std::memcpy(&sv4, &sitesV2[i], sizeof(LLVMIRPicSiteProfile));
            }

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(sitesArr);
            sqInt row = interpreterProxy->instantiateClassindexableSize(
                interpreterProxy->classArray(), rowWidth);
            sitesArr = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!row) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }

            interpreterProxy->storePointerofObjectwithValue(
                0, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.bc_off)));
            interpreterProxy->storePointerofObjectwithValue(
                1, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.nargs)));
            interpreterProxy->storePointerofObjectwithValue(
                2, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.state)));
            interpreterProxy->storePointerofObjectwithValue(
                3, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.rcvr_class_idx)));

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(sitesArr);
            interpreterProxy->pushRemappableOop(row);
            sqInt cHdrOop = makeUInt64(sv4.callee_header_oop);
            row = interpreterProxy->popRemappableOop();
            sitesArr = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!cHdrOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(4, row, cHdrOop);

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(sitesArr);
            interpreterProxy->pushRemappableOop(row);
            sqInt cHashOop = makeUInt64(sv4.callee_hash);
            row = interpreterProxy->popRemappableOop();
            sitesArr = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!cHashOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(5, row, cHashOop);

            interpreterProxy->storePointerofObjectwithValue(
                6, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.callee_bc_len)));
            interpreterProxy->storePointerofObjectwithValue(
                7, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.callee_prim_idx)));

            interpreterProxy->pushRemappableOop(outer);
            interpreterProxy->pushRemappableOop(sitesArr);
            interpreterProxy->pushRemappableOop(row);
            sqInt cLitHashOop = makeUInt64(sv4.callee_lit_hash);
            row = interpreterProxy->popRemappableOop();
            sitesArr = interpreterProxy->popRemappableOop();
            outer = interpreterProxy->popRemappableOop();
            if (!cLitHashOop) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(8, row, cLitHashOop);

            if (useV4) {
                interpreterProxy->storePointerofObjectwithValue(
                    9, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.arg0_class_idx)));
                interpreterProxy->storePointerofObjectwithValue(
                    10, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.arg1_class_idx)));
                interpreterProxy->storePointerofObjectwithValue(
                    11, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(sv4.pic_flags)));
            }

            interpreterProxy->storePointerofObjectwithValue(
                static_cast<sqInt>(i), sitesArr, row);
        }

        return interpreterProxy->methodReturnValue(outer);
    });
}
ORC_ACCESSOR_DEPTH(primitivePicProfileFor);

/* 22. primitiveResetTelemetry (0 args) -> true */
ORC_EXPORT(sqInt)
primitiveResetTelemetry(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V2
         || !g_vm_iface->reset_telemetry) {
            return failWith(PrimErrUnsupported,
                            "VM ORC telemetry requires ABI v2 (reset_telemetry unavailable)");
        }

        g_vm_iface->reset_telemetry();
        return interpreterProxy->methodReturnBool(1);
    });
}
ORC_ACCESSOR_DEPTH(primitiveResetTelemetry);

/* =========================================================================
 * Phase 3 Wave 3B: Live-Editable Primitive Compilation & Mutable Override Hooks
 * ========================================================================= */
static CompiledObjectResult compilePrimitivePayloadToObject(const std::string &srcBytes,
                                                            const std::string &symbolName,
                                                            const std::string &unitName,
                                                            int optLevel,
                                                            const CompileEnvSnapshot &env) {
    CompiledObjectResult result;
    result.is_primitive = true;

    if (!env.jtmb) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "JITTargetMachineBuilder unavailable";
        return result;
    }

    std::string llvmError; /* outlives ctx, whose handler writes to it */
    auto ctx = std::make_unique<llvm::LLVMContext>();
    ctx->setDiagnosticHandler(std::make_unique<CompileDiagnosticHandler>(llvmError));
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> M = llvm::parseAssemblyString(
        llvm::StringRef(srcBytes.data(), srcBytes.size()), diag, *ctx);
    if (!M) {
        std::string diagStr;
        llvm::raw_string_ostream os(diagStr);
        diag.print(unitName.c_str(), os, /*ShowColors=*/false);
        os.flush();
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(diagStr);
        return result;
    }

    M->setModuleIdentifier(unitName);

    llvm::CallingConv::ID e0CC = env.target_triple.isAArch64()
        ? llvm::CallingConv::PreserveNone
        : llvm::CallingConv::GHC;

    std::string errMsg;
    bool isExternC = false;
    if (!validateModuleSecurity(*M, env.data_layout, e0CC, env.preserve_most_cold_helpers,
                                env.allowed_extern_syms, /*allowExternC=*/true,
                                &isExternC, errMsg)) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(errMsg);
        return result;
    }
    result.is_extern_c = isExternC;

    llvm::Function *userFn = M->getFunction(symbolName);
    if (!userFn || userFn->isDeclaration()) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = "primitive symbol '" + symbolName + "' not defined in IR module";
        return result;
    }
    llvm::FunctionType *voidFnTy = llvm::FunctionType::get(
        llvm::Type::getVoidTy(*ctx), /*isVarArg=*/false);
    if (userFn->getFunctionType() != voidFnTy) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = "primitive symbol '" + symbolName + "' must have signature void ()";
        return result;
    }
    if (userFn->getCallingConv() != llvm::CallingConv::C) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = "primitive symbol '" + symbolName + "' must use C calling convention";
        return result;
    }

    {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrBadArgument;
            result.error_msg = "input primitive IR verification failed: " + verStr;
            return result;
        }
    }

    M->setTargetTriple(env.target_triple);
    M->setDataLayout(env.data_layout);

    for (llvm::Function &F : *M) {
        if (!F.isDeclaration()) {
            F.setLinkage(llvm::GlobalValue::InternalLinkage);
            F.setVisibility(llvm::GlobalValue::DefaultVisibility);
        }
    }
    for (llvm::GlobalVariable &GV : M->globals()) {
        if (!GV.isDeclaration()) {
            GV.setLinkage((GV.getName().empty() || GV.hasPrivateLinkage())
                ? llvm::GlobalValue::PrivateLinkage
                : llvm::GlobalValue::InternalLinkage);
            GV.setVisibility(llvm::GlobalValue::DefaultVisibility);
        }
    }

    llvm::Type *i64Ty = llvm::Type::getInt64Ty(*ctx);
    llvm::PointerType *ptrTy = llvm::PointerType::getUnqual(*ctx);
    auto *activeGV = new llvm::GlobalVariable(
        *M, i64Ty, /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_unit_active");
    activeGV->setDSOLocal(false);

    auto *hitsGV = new llvm::GlobalVariable(
        *M, llvm::ArrayType::get(i64Ty, 1),
        /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_unit_hits");
    hitsGV->setDSOLocal(false);

    auto *activeScopeGV = new llvm::GlobalVariable(
        *M, ptrTy, /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_active_invoke_scope");
    activeScopeGV->setDSOLocal(false);

    llvm::Constant *one64 = llvm::ConstantInt::get(i64Ty, 1ULL);
    llvm::Constant *nullPtr = llvm::ConstantPointerNull::get(ptrTy);
    auto emitPrimWrapper = [&](const char *wrapperName, bool maskInvokeScope) {
        llvm::Function *wFn = llvm::Function::Create(
            voidFnTy, llvm::GlobalValue::ExternalLinkage, wrapperName, M.get());
        wFn->addFnAttr(llvm::Attribute::NoUnwind);
        wFn->addFnAttr(llvm::Attribute::NoInline);

        llvm::BasicBlock *bb = llvm::BasicBlock::Create(*ctx, "entry", wFn);
        llvm::IRBuilder<> B(bb);
        llvm::Value *a0 = B.CreateLoad(i64Ty, activeGV, /*isVolatile=*/true);
        B.CreateStore(B.CreateAdd(a0, one64), activeGV, /*isVolatile=*/true);
        llvm::Value *hitsElemPtr = B.CreateInBoundsGEP(
            i64Ty, hitsGV, llvm::ConstantInt::get(i64Ty, 0ULL));
        llvm::Value *h0 = B.CreateLoad(i64Ty, hitsElemPtr, /*isVolatile=*/false);
        B.CreateStore(B.CreateAdd(h0, one64), hitsElemPtr, /*isVolatile=*/false);

        llvm::Value *savedScope = nullptr;
        if (maskInvokeScope) {
            savedScope = B.CreateLoad(ptrTy, activeScopeGV, /*isVolatile=*/true);
            B.CreateStore(nullPtr, activeScopeGV, /*isVolatile=*/true);
        }

        llvm::CallInst *ci = B.CreateCall(userFn);
        ci->setTailCallKind(llvm::CallInst::TCK_None);
        ci->addFnAttr(llvm::Attribute::NoInline);

        if (maskInvokeScope) {
            B.CreateStore(savedScope, activeScopeGV, /*isVolatile=*/true);
        }

        llvm::Value *a2 = B.CreateLoad(i64Ty, activeGV, /*isVolatile=*/true);
        B.CreateStore(B.CreateSub(a2, one64), activeGV, /*isVolatile=*/true);
        B.CreateRetVoid();
    };

    emitPrimWrapper("__pharo_orc_entry_0", /*maskInvokeScope=*/true);
    emitPrimWrapper("__pharo_orc_invoke_0", /*maskInvokeScope=*/false);

    {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "post-wrapper primitive IR verification failed: " + verStr;
            return result;
        }
    }

    llvm::orc::JITTargetMachineBuilder localJTMB = *env.jtmb;
    switch (optLevel) {
        case 0: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::None); break;
        case 1: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Less); break;
        case 2: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Default); break;
        default: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Aggressive); break;
    }
    auto tmExp = localJTMB.createTargetMachine();
    if (!tmExp) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "createTargetMachine failed: " + llvm::toString(tmExp.takeError());
        return result;
    }
    std::unique_ptr<llvm::TargetMachine> TM = std::move(*tmExp);

    if (!runOptimizationPasses(*M, *TM, optLevel, env.pipeline_mode,
                               env.hot_cold_split, errMsg)) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = std::move(errMsg);
        return result;
    }
    if (!checkCompileOutcome(unitName, llvmError, result)) {
        return result;
    }

    llvm::SmallVector<char, 0> objVec;
    {
        llvm::raw_svector_ostream objOS(objVec);
        llvm::legacy::PassManager codegenPM;
        if (TM->addPassesToEmitFile(codegenPM, objOS, nullptr,
                                    llvm::CodeGenFileType::ObjectFile)) {
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "TargetMachine cannot emit primitive object file";
            return result;
        }
        codegenPM.run(*M);
    }
    if (!checkCompileOutcome(unitName, llvmError, result)) {
        return result;
    }
    if (objVec.empty()) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "TargetMachine emitted empty primitive object file";
        return result;
    }

    UnitEntry ue;
    ue.fn_name = symbolName;
    result.entries.push_back(std::move(ue));
    result.obj_bytes.assign(objVec.data(), objVec.size());
    result.ok = true;
    return result;
}

/* 23. primitiveCompilePrimitive (4 args: irString, symbolName, unitName, optLevel) -> unitHandle */
ORC_EXPORT(sqInt)
primitiveCompilePrimitive(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();
        if (interpreterProxy->methodArgumentCount() != 4) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3) {
            return failWith(PrimErrUnsupported, "Live primitive overrides require ABI v3+");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported, "LLVMOrcPlugin disabled");
        }

        sqInt optOop  = interpreterProxy->stackValue(0);
        sqInt nameOop = interpreterProxy->stackValue(1);
        sqInt symOop  = interpreterProxy->stackValue(2);
        sqInt irOop   = interpreterProxy->stackValue(3);

        std::string irBytes, symName, unitName;
        if (!extractBytes(irOop, irBytes) || irBytes.empty()
         || !extractBytes(symOop, symName) || symName.empty()
         || !extractBytes(nameOop, unitName)
         || !interpreterProxy->isIntegerObject(optOop)) {
            return failWith(PrimErrBadArgument, "invalid arguments to primitiveCompilePrimitive");
        }
        sqInt optLevel = interpreterProxy->integerValueOf(optOop);
        if (optLevel < 0 || optLevel > 3) {
            return failWith(PrimErrBadArgument, "optLevel must be in 0..3");
        }
        if (unitName.empty()) {
            unitName = "live_prim_" + symName;
        }

        if (!ensureJIT()) {
            return failWith(PrimErrGenericFailure, g_last_error);
        }

        CompileEnvSnapshot env = captureCompileEnv();

        CompiledObjectResult compiled = compilePrimitivePayloadToObject(
            irBytes, symName, unitName, static_cast<int>(optLevel), env);
        if (!compiled.ok) {
            return failWith(compiled.error_code, compiled.error_msg);
        }

        int64_t unitHandle = 0;
        std::string matErr;
        sqInt matCode = PrimErrGenericFailure;
        if (!materializeObjectUnit(unitName, compiled, unitHandle, matErr, matCode)) {
            return failWith(matCode, matErr);
        }

        g_last_error.clear();
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(unitHandle));
    });
}
ORC_ACCESSOR_DEPTH(primitiveCompilePrimitive);

static bool lookupLivePrimitiveUnit(sqInt unitHOop, UnitRecord *&outUnit) {
    outUnit = nullptr;
    if (!interpreterProxy->isIntegerObject(unitHOop)) {
        g_last_error = "unitHandle must be a SmallInteger";
        return false;
    }
    int64_t unitH = static_cast<int64_t>(interpreterProxy->integerValueOf(unitHOop));
    uint32_t unitIdx = 0;
    uint16_t unitGen = 0;
    if (!unpackHandle(unitH, HANDLE_UNIT, unitIdx, unitGen)) {
        return false;
    }
    if (unitIdx >= g_units.size()) {
        g_last_error = "invalid or retired primitive unitHandle";
        return false;
    }
    UnitRecord &unit = g_units[unitIdx];
    if (!unit.in_use || unit.retired || unit.gen != unitGen) {
        g_last_error = "invalid or retired primitive unitHandle";
        return false;
    }
    if (!unit.is_primitive || unit.is_generic_dispatcher
     || unit.entries.empty() || unit.entries[0].fn_ptr == nullptr
     || unit.entries[0].invoke_ptr == nullptr) {
        g_last_error = "unitHandle is not a compiled primitive unit";
        return false;
    }
    outUnit = &unit;
    return true;
}

/* 24. primitiveRegisterNumberedPrimitive (2 args: unitHandle, primIndex) -> true */
ORC_EXPORT(sqInt)
primitiveRegisterNumberedPrimitive(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 2) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3
         || !g_vm_iface->register_numbered_primitive) {
            return failWith(PrimErrUnsupported, "VM ORC ABI v3+ required for register_numbered_primitive");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported, "LLVMOrcPlugin disabled");
        }

        sqInt primIdxOop = interpreterProxy->stackValue(0);
        sqInt unitHOop   = interpreterProxy->stackValue(1);
        if (!interpreterProxy->isIntegerObject(unitHOop) || !interpreterProxy->isIntegerObject(primIdxOop)) {
            return failWith(PrimErrBadArgument, "invalid arguments to primitiveRegisterNumberedPrimitive");
        }
        sqInt primIdx = interpreterProxy->integerValueOf(primIdxOop);
        if (primIdx <= 0 || primIdx > 0x7FFFFFFF) {
            return failWith(PrimErrBadArgument, "primIndex must be a positive integer");
        }

        UnitRecord *unit = nullptr;
        if (!lookupLivePrimitiveUnit(unitHOop, unit)) {
            return failWithCurrent(PrimErrBadArgument);
        }

        void *origFn = nullptr;
        int rc = g_vm_iface->register_numbered_primitive(
            static_cast<int32_t>(primIdx), unit->entries[0].fn_ptr, unit->unit_id, &origFn);
        if (rc <= 0) {
            return failWith(PrimErrGenericFailure, "register_numbered_primitive failed");
        }
        unit->live_slot_count++;
        return interpreterProxy->methodReturnBool(1);
    });
}
ORC_ACCESSOR_DEPTH(primitiveRegisterNumberedPrimitive);

/* 25. primitiveUnregisterNumberedPrimitive (1 arg: primIndex) -> bool */
ORC_EXPORT(sqInt)
primitiveUnregisterNumberedPrimitive(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3
         || !g_vm_iface->unregister_numbered_primitive) {
            return failWith(PrimErrUnsupported, "VM ORC ABI v3+ required");
        }
        sqInt primIdxOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(primIdxOop)) {
            return failWith(PrimErrBadArgument, "primIndex must be a SmallInteger");
        }
        sqInt primIdx = interpreterProxy->integerValueOf(primIdxOop);
        int rc = g_vm_iface->unregister_numbered_primitive(static_cast<int32_t>(primIdx));
        if (rc < 0) {
            return failWith(PrimErrBadArgument, "invalid primIndex");
        }
        return interpreterProxy->methodReturnBool(rc > 0 ? 1 : 0);
    });
}
ORC_ACCESSOR_DEPTH(primitiveUnregisterNumberedPrimitive);

/* 26. primitiveRegisterNamedPrimitive (3 args: unitHandle, moduleName, primName) -> true */
ORC_EXPORT(sqInt)
primitiveRegisterNamedPrimitive(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 3) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3
         || !g_vm_iface->register_named_primitive) {
            return failWith(PrimErrUnsupported, "VM ORC ABI v3+ required for register_named_primitive");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported, "LLVMOrcPlugin disabled");
        }

        sqInt primNameOop = interpreterProxy->stackValue(0);
        sqInt modNameOop  = interpreterProxy->stackValue(1);
        sqInt unitHOop    = interpreterProxy->stackValue(2);
        std::string modName, primName;
        if (!interpreterProxy->isIntegerObject(unitHOop)
         || !extractBytes(modNameOop, modName) || modName.empty()
         || modName.find('\0') != std::string::npos
         || !extractBytes(primNameOop, primName) || primName.empty()
         || primName.find('\0') != std::string::npos) {
            return failWith(PrimErrBadArgument, "invalid arguments to primitiveRegisterNamedPrimitive");
        }

        UnitRecord *unit = nullptr;
        if (!lookupLivePrimitiveUnit(unitHOop, unit)) {
            return failWithCurrent(PrimErrBadArgument);
        }

        void *origFn = nullptr;
        int rc = g_vm_iface->register_named_primitive(
            modName.c_str(), primName.c_str(), unit->entries[0].fn_ptr, unit->unit_id, &origFn);
        if (rc <= 0) {
            return failWith(PrimErrGenericFailure, "register_named_primitive failed");
        }
        unit->live_slot_count++;
        return interpreterProxy->methodReturnBool(1);
    });
}
ORC_ACCESSOR_DEPTH(primitiveRegisterNamedPrimitive);

/* 27. primitiveUnregisterNamedPrimitive (2 args: moduleName, primName) -> bool */
ORC_EXPORT(sqInt)
primitiveUnregisterNamedPrimitive(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 2) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3
         || !g_vm_iface->unregister_named_primitive) {
            return failWith(PrimErrUnsupported, "VM ORC ABI v3+ required");
        }
        sqInt primNameOop = interpreterProxy->stackValue(0);
        sqInt modNameOop  = interpreterProxy->stackValue(1);
        std::string modName, primName;
        if (!extractBytes(modNameOop, modName) || modName.empty()
         || modName.find('\0') != std::string::npos
         || !extractBytes(primNameOop, primName) || primName.empty()
         || primName.find('\0') != std::string::npos) {
            return failWith(PrimErrBadArgument, "invalid arguments to primitiveUnregisterNamedPrimitive");
        }
        int rc = g_vm_iface->unregister_named_primitive(modName.c_str(), primName.c_str());
        if (rc < 0) {
            return failWith(PrimErrBadArgument, "unregister_named_primitive failed");
        }
        return interpreterProxy->methodReturnBool(rc > 0 ? 1 : 0);
    });
}
ORC_ACCESSOR_DEPTH(primitiveUnregisterNamedPrimitive);

/* 28. primitiveListPrimitiveOverrides (0 args) -> Array of #(kind primIdx unitId modName primName) */
ORC_EXPORT(sqInt)
primitiveListPrimitiveOverrides(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3
         || !g_vm_iface->list_primitive_overrides) {
            return failWith(PrimErrUnsupported, "VM ORC ABI v3+ required");
        }
        LLVMIRPrimitiveOverrideInfo items[256];
        uint32_t count = g_vm_iface->list_primitive_overrides(items, 256U);
        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), static_cast<sqInt>(count));
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        for (uint32_t i = 0U; i < count; i++) {
            const LLVMIRPrimitiveOverrideInfo &it = items[i];
            interpreterProxy->pushRemappableOop(arr);
            sqInt row = interpreterProxy->instantiateClassindexableSize(
                interpreterProxy->classArray(), 5);
            arr = interpreterProxy->popRemappableOop();
            if (!row) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(
                0, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(it.kind)));
            interpreterProxy->storePointerofObjectwithValue(
                1, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(it.prim_idx)));
            interpreterProxy->storePointerofObjectwithValue(
                2, row, interpreterProxy->integerObjectOf(static_cast<sqInt>(it.unit_id)));

            interpreterProxy->pushRemappableOop(arr);
            interpreterProxy->pushRemappableOop(row);
            sqInt modStr = makeByteString(std::string(it.module_name));
            row = interpreterProxy->popRemappableOop();
            arr = interpreterProxy->popRemappableOop();
            if (!modStr) return failWith(PrimErrNoMemory, "VM object allocation failed");
            interpreterProxy->storePointerofObjectwithValue(3, row, modStr);

            interpreterProxy->pushRemappableOop(arr);
            interpreterProxy->pushRemappableOop(row);
            sqInt fnStr = makeByteString(std::string(it.prim_name));
            row = interpreterProxy->popRemappableOop();
            arr = interpreterProxy->popRemappableOop();
            if (!fnStr) return failWith(PrimErrNoMemory, "VM object allocation failed");
            interpreterProxy->storePointerofObjectwithValue(4, row, fnStr);

            interpreterProxy->storePointerofObjectwithValue(static_cast<sqInt>(i), arr, row);
        }
        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitiveListPrimitiveOverrides);

/* 29. primitiveUnregisterAllPrimitives (0 args) -> true */
ORC_EXPORT(sqInt)
primitiveUnregisterAllPrimitives(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3
         || !g_vm_iface->unregister_all_primitives) {
            return failWith(PrimErrUnsupported, "VM ORC ABI v3+ required");
        }
        g_vm_iface->unregister_all_primitives();
        return interpreterProxy->methodReturnBool(1);
    });
}
ORC_ACCESSOR_DEPTH(primitiveUnregisterAllPrimitives);

/* =========================================================================
 * ABI v4: Live Tier-3 ORC Generic Decision-Tree Dispatchers
 * ========================================================================= */
static bool isExactGenericOrcFnSignature(const llvm::FunctionType *ft) {
    if (!ft || ft->isVarArg()) {
        return false;
    }
    if (!ft->getReturnType()->isIntegerTy(32)) {
        return false;
    }
    if (ft->getNumParams() != 5) {
        return false;
    }
    return ft->getParamType(0)->isPointerTy()
        && ft->getParamType(1)->isPointerTy()
        && ft->getParamType(2)->isIntegerTy(32)
        && ft->getParamType(3)->isPointerTy()
        && ft->getParamType(4)->isIntegerTy(64);
}

static CompiledObjectResult compileGenericDispatcherPayloadToObject(const std::string &srcBytes,
                                                                    const std::string &symbolName,
                                                                    const std::string &unitName,
                                                                    int optLevel,
                                                                    const CompileEnvSnapshot &env) {
    CompiledObjectResult result;
    result.is_generic_dispatcher = true;

    if (!env.jtmb) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "JITTargetMachineBuilder unavailable";
        return result;
    }

    std::string llvmError; /* outlives ctx, whose handler writes to it */
    auto ctx = std::make_unique<llvm::LLVMContext>();
    ctx->setDiagnosticHandler(std::make_unique<CompileDiagnosticHandler>(llvmError));
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> M = llvm::parseAssemblyString(
        llvm::StringRef(srcBytes.data(), srcBytes.size()), diag, *ctx);
    if (!M) {
        std::string diagStr;
        llvm::raw_string_ostream os(diagStr);
        diag.print(unitName.c_str(), os, /*ShowColors=*/false);
        os.flush();
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(diagStr);
        return result;
    }

    M->setModuleIdentifier(unitName);

    llvm::CallingConv::ID e0CC = env.target_triple.isAArch64()
        ? llvm::CallingConv::PreserveNone
        : llvm::CallingConv::GHC;

    std::string errMsg;
    if (!validateModuleSecurity(*M, env.data_layout, e0CC, env.preserve_most_cold_helpers,
                                env.allowed_extern_syms, /*allowExternC=*/false,
                                nullptr, errMsg)) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = std::move(errMsg);
        return result;
    }

    llvm::Function *userFn = M->getFunction(symbolName);
    if (!userFn || userFn->isDeclaration()) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = "generic dispatcher symbol '" + symbolName + "' not defined in IR module";
        return result;
    }
    if (!isExactGenericOrcFnSignature(userFn->getFunctionType())) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = "generic dispatcher symbol '" + symbolName +
                           "' must have signature i32 (ptr, ptr, i32, ptr, i64)";
        return result;
    }
    if (userFn->getCallingConv() != llvm::CallingConv::C) {
        result.error_code = PrimErrBadArgument;
        result.error_msg = "generic dispatcher symbol '" + symbolName + "' must use C calling convention";
        return result;
    }

    {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrBadArgument;
            result.error_msg = "input generic dispatcher IR verification failed: " + verStr;
            return result;
        }
    }

    M->setTargetTriple(env.target_triple);
    M->setDataLayout(env.data_layout);

    for (llvm::Function &F : *M) {
        if (!F.isDeclaration()) {
            F.setLinkage(llvm::GlobalValue::InternalLinkage);
            F.setVisibility(llvm::GlobalValue::DefaultVisibility);
        }
    }
    for (llvm::GlobalVariable &GV : M->globals()) {
        if (!GV.isDeclaration()) {
            GV.setLinkage((GV.getName().empty() || GV.hasPrivateLinkage())
                ? llvm::GlobalValue::PrivateLinkage
                : llvm::GlobalValue::InternalLinkage);
            GV.setVisibility(llvm::GlobalValue::DefaultVisibility);
        }
    }

    /* Inline userFn directly into __pharo_orc_entry_0 during AlwaysInlinerPass so
     * the decision tree executes as a single flat leaf function. */
    if (!userFn->hasFnAttribute(llvm::Attribute::NoInline)) {
        userFn->addFnAttr(llvm::Attribute::AlwaysInline);
    }

    llvm::Type *i64Ty = llvm::Type::getInt64Ty(*ctx);
    llvm::Type *i32Ty = llvm::Type::getInt32Ty(*ctx);
    llvm::PointerType *ptrTy = llvm::PointerType::getUnqual(*ctx);
    llvm::FunctionType *gdFnTy = llvm::FunctionType::get(
        i32Ty, {ptrTy, ptrTy, i32Ty, ptrTy, i64Ty}, /*isVarArg=*/false);

    auto *activeGV = new llvm::GlobalVariable(
        *M, i64Ty, /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_unit_active");
    activeGV->setDSOLocal(false);

    auto *hitsGV = new llvm::GlobalVariable(
        *M, llvm::ArrayType::get(i64Ty, 1),
        /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, "__pharo_orc_unit_hits");
    hitsGV->setDSOLocal(false);

    llvm::Constant *one64 = llvm::ConstantInt::get(i64Ty, 1ULL);
    llvm::Function *wrapper = llvm::Function::Create(
        gdFnTy, llvm::GlobalValue::ExternalLinkage, "__pharo_orc_entry_0", M.get());
    wrapper->addFnAttr(llvm::Attribute::NoUnwind);
    wrapper->addFnAttr(llvm::Attribute::NoInline);

    llvm::BasicBlock *bb = llvm::BasicBlock::Create(*ctx, "entry", wrapper);
    llvm::IRBuilder<> B(bb);
    llvm::Value *a0 = B.CreateLoad(i64Ty, activeGV, /*isVolatile=*/true);
    B.CreateStore(B.CreateAdd(a0, one64), activeGV, /*isVolatile=*/true);
    llvm::Value *hitsElemPtr = B.CreateInBoundsGEP(
        i64Ty, hitsGV, llvm::ConstantInt::get(i64Ty, 0ULL));
    llvm::Value *h0 = B.CreateLoad(i64Ty, hitsElemPtr, /*isVolatile=*/false);
    B.CreateStore(B.CreateAdd(h0, one64), hitsElemPtr, /*isVolatile=*/false);

    llvm::SmallVector<llvm::Value *, 5> callArgs;
    for (llvm::Argument &arg : wrapper->args()) {
        callArgs.push_back(&arg);
    }
    llvm::CallInst *ci = B.CreateCall(userFn, callArgs);
    ci->setTailCallKind(llvm::CallInst::TCK_None);
    ci->addFnAttr(llvm::Attribute::NoInline);

    llvm::Value *a2 = B.CreateLoad(i64Ty, activeGV, /*isVolatile=*/true);
    B.CreateStore(B.CreateSub(a2, one64), activeGV, /*isVolatile=*/true);
    B.CreateRet(ci);

    {
        std::string verStr;
        llvm::raw_string_ostream verOS(verStr);
        if (llvm::verifyModule(*M, &verOS)) {
            verOS.flush();
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "post-wrapper generic dispatcher IR verification failed: " + verStr;
            return result;
        }
    }

    llvm::orc::JITTargetMachineBuilder localJTMB = *env.jtmb;
    switch (optLevel) {
        case 0: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::None); break;
        case 1: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Less); break;
        case 2: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Default); break;
        default: localJTMB.setCodeGenOptLevel(llvm::CodeGenOptLevel::Aggressive); break;
    }
    auto tmExp = localJTMB.createTargetMachine();
    if (!tmExp) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "createTargetMachine failed: " + llvm::toString(tmExp.takeError());
        return result;
    }
    std::unique_ptr<llvm::TargetMachine> TM = std::move(*tmExp);

    if (!runOptimizationPasses(*M, *TM, optLevel, env.pipeline_mode,
                               env.hot_cold_split, errMsg)) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = std::move(errMsg);
        return result;
    }
    if (!checkCompileOutcome(unitName, llvmError, result)) {
        return result;
    }

    llvm::SmallVector<char, 0> objVec;
    {
        llvm::raw_svector_ostream objOS(objVec);
        llvm::legacy::PassManager codegenPM;
        if (TM->addPassesToEmitFile(codegenPM, objOS, nullptr,
                                    llvm::CodeGenFileType::ObjectFile)) {
            result.error_code = PrimErrGenericFailure;
            result.error_msg = "TargetMachine cannot emit generic dispatcher object file";
            return result;
        }
        codegenPM.run(*M);
    }
    if (!checkCompileOutcome(unitName, llvmError, result)) {
        return result;
    }
    if (objVec.empty()) {
        result.error_code = PrimErrGenericFailure;
        result.error_msg = "TargetMachine emitted empty generic dispatcher object file";
        return result;
    }

    UnitEntry ue;
    ue.fn_name = symbolName;
    result.entries.push_back(std::move(ue));
    result.obj_bytes.assign(objVec.data(), objVec.size());
    result.ok = true;
    return result;
}

static void releaseDisplacedGenericDispatcherUnit(uint32_t dispId) {
    auto it = g_generic_disp_owners.find(dispId);
    if (it == g_generic_disp_owners.end()) {
        return;
    }
    uint32_t oldUnitIdx = it->second.first;
    uint32_t oldUnitId  = it->second.second;
    g_generic_disp_owners.erase(it);
    if (oldUnitIdx < g_units.size()) {
        UnitRecord &oldUnit = g_units[oldUnitIdx];
        if (oldUnit.in_use && oldUnit.unit_id == oldUnitId) {
            if (oldUnit.live_slot_count > 0U) {
                oldUnit.live_slot_count--;
            }
            if (!oldUnit.retired && oldUnit.live_slot_count == 0U) {
                oldUnit.retired = true;
                oldUnit.gen = nextGen(oldUnit.gen);
            }
        }
    }
}

/* 30. primitiveInstallGenericDispatcher (5 args: dispatcherId, descEpoch, irString, symbolName, optLevel) -> unitHandle */
ORC_EXPORT(sqInt)
primitiveInstallGenericDispatcher(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();
        if (interpreterProxy->methodArgumentCount() != 5) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION
         || !g_vm_iface->register_generic_dispatcher) {
            return failWith(PrimErrUnsupported, "Generic dispatch ORC hooks require VM ORC ABI v4+");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }

        sqInt dispIdOop = interpreterProxy->stackValue(4);
        sqInt epochOop  = interpreterProxy->stackValue(3);
        sqInt irOop     = interpreterProxy->stackValue(2);
        sqInt symOop    = interpreterProxy->stackValue(1);
        sqInt optOop    = interpreterProxy->stackValue(0);

        if (!interpreterProxy->isIntegerObject(dispIdOop)
         || !interpreterProxy->isIntegerObject(epochOop)
         || !interpreterProxy->isIntegerObject(optOop)) {
            return failWith(PrimErrBadArgument,
                            "dispatcherId, descEpoch, and optLevel must be SmallIntegers");
        }
        sqInt dispIdVal = interpreterProxy->integerValueOf(dispIdOop);
        sqInt epochVal  = interpreterProxy->integerValueOf(epochOop);
        sqInt optLevel  = interpreterProxy->integerValueOf(optOop);
        if (dispIdVal < 1 || dispIdVal > 65535) {
            return failWith(PrimErrBadArgument, "dispatcherId must be in 1..65535");
        }
        if (epochVal < 0) {
            return failWith(PrimErrBadArgument, "descEpoch must be non-negative");
        }
        if (optLevel < 0 || optLevel > 3) {
            return failWith(PrimErrBadArgument, "optLevel must be in 0..3");
        }

        std::string irBytes, symName;
        if (!extractBytes(irOop, irBytes) || irBytes.empty()
         || !extractBytes(symOop, symName) || symName.empty()) {
            return failWith(PrimErrBadArgument, "irString and symbolName must be non-empty byte objects");
        }

        if (!ensureJIT()) {
            return failWith(PrimErrGenericFailure, g_last_error);
        }

        std::string unitName = "gd_" + std::to_string(dispIdVal) + "_e" + std::to_string(epochVal);
        CompileEnvSnapshot env = captureCompileEnv();
        CompiledObjectResult compiled = compileGenericDispatcherPayloadToObject(
            irBytes, symName, unitName, static_cast<int>(optLevel), env);
        if (!compiled.ok) {
            return failWith(compiled.error_code, compiled.error_msg);
        }

        int64_t unitHandle = 0;
        std::string matErr;
        sqInt matCode = PrimErrGenericFailure;
        if (!materializeObjectUnit(unitName, compiled, unitHandle, matErr, matCode)) {
            return failWith(matCode, matErr);
        }

        uint32_t unitIdx = 0;
        uint16_t unitGen = 0;
        (void)unpackHandle(unitHandle, HANDLE_UNIT, unitIdx, unitGen);
        UnitRecord &unit = g_units[unitIdx];
        auto fnPtr = reinterpret_cast<LLVMIRGenericOrcFn>(unit.entries[0].fn_ptr);

        uint32_t dispId = static_cast<uint32_t>(dispIdVal);
        int rc = g_vm_iface->register_generic_dispatcher(
            dispId, static_cast<uint64_t>(epochVal), fnPtr, unit.unit_id);
        if (rc <= 0) {
            unit.retired = true;
            unit.gen = nextGen(unit.gen);
            tryReclaimRetired();
            return failWith(PrimErrGenericFailure, "VM register_generic_dispatcher failed");
        }

        releaseDisplacedGenericDispatcherUnit(dispId);
        unit.live_slot_count++;
        g_generic_disp_owners[dispId] = std::make_pair(unitIdx, unit.unit_id);
        tryReclaimRetired();

        g_last_error.clear();
        return interpreterProxy->methodReturnInteger(static_cast<sqInt>(unitHandle));
    });
}
ORC_ACCESSOR_DEPTH(primitiveInstallGenericDispatcher);

/* 31. primitiveUninstallGenericDispatcher (1 arg: dispatcherId) -> Boolean */
ORC_EXPORT(sqInt)
primitiveUninstallGenericDispatcher(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION
         || !g_vm_iface->unregister_generic_dispatcher) {
            return failWith(PrimErrUnsupported, "Generic dispatch ORC hooks require VM ORC ABI v4+");
        }
        sqInt dispIdOop = interpreterProxy->stackValue(0);
        if (!interpreterProxy->isIntegerObject(dispIdOop)) {
            return failWith(PrimErrBadArgument, "dispatcherId must be a SmallInteger");
        }
        sqInt dispIdVal = interpreterProxy->integerValueOf(dispIdOop);
        if (dispIdVal < 1 || dispIdVal > 65535) {
            return failWith(PrimErrBadArgument, "dispatcherId must be in 1..65535");
        }
        uint32_t dispId = static_cast<uint32_t>(dispIdVal);
        int rc = g_vm_iface->unregister_generic_dispatcher(dispId);
        if (rc < 0) {
            return failWith(PrimErrBadArgument, "VM unregister_generic_dispatcher failed");
        }
        releaseDisplacedGenericDispatcherUnit(dispId);
        tryReclaimRetired();
        g_last_error.clear();
        return interpreterProxy->methodReturnBool(rc > 0 ? 1 : 0);
    });
}
ORC_ACCESSOR_DEPTH(primitiveUninstallGenericDispatcher);

/* 32. primitiveGenericDispatchStats (0 args) ->
 *     #(cacheHits cacheMisses resolves orcDirectHits orcIndexHits
 *       ambiguousCount notFoundCount activeCacheEntries cacheFlushes) */
ORC_EXPORT(sqInt)
primitiveGenericDispatchStats(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (interpreterProxy->methodArgumentCount() != 0) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION
         || !g_vm_iface->generic_dispatch_stats) {
            return failWith(PrimErrUnsupported, "generic_dispatch_stats requires VM ORC ABI v4+");
        }

        uint64_t stats[9] = {};
        g_vm_iface->generic_dispatch_stats(stats);

        sqInt arr = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classArray(), 9);
        if (!arr) {
            return failWith(PrimErrNoMemory, "VM object allocation failed");
        }
        for (sqInt i = 0; i < 9; i++) {
            interpreterProxy->pushRemappableOop(arr);
            sqInt v = makeUInt64(stats[i]);
            arr = interpreterProxy->popRemappableOop();
            if (!v) {
                return failWith(PrimErrNoMemory, "VM object allocation failed");
            }
            interpreterProxy->storePointerofObjectwithValue(i, arr, v);
        }
        return interpreterProxy->methodReturnValue(arr);
    });
}
ORC_ACCESSOR_DEPTH(primitiveGenericDispatchStats);

/* 33. primitiveInvokePrimitiveUnit (1+ args: unitHandle [, arg1, ...]) -> primitive result */
ORC_EXPORT(sqInt)
primitiveInvokePrimitiveUnit(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        if (!g_vm_iface || g_vm_abi_version < LLVMIR_ORC_ABI_VERSION_V3) {
            return failWith(PrimErrUnsupported, "Direct primitive unit invocation requires ABI v3+");
        }
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }
        sqInt argCount = interpreterProxy->methodArgumentCount();
        if (argCount < 1) {
            return failWith(PrimErrBadNumArgs,
                            "primitiveInvokePrimitiveUnit expects at least 1 argument (unitHandle)");
        }
        UnitRecord *unit = nullptr;
        if (!lookupLivePrimitiveUnit(interpreterProxy->stackValue(argCount - 1), unit)) {
            return failWithCurrent(PrimErrBadArgument);
        }
        auto fn = reinterpret_cast<void (*)()>(unit->entries[0].invoke_ptr);
        g_last_error.clear();
        InvokePrimitiveScope invokeScope(static_cast<int64_t>(argCount) + 1);
        fn();
        sqInt resOop = invokeScope.takeResultOop();
        if (invokeScope.bad_pop) {
            return failWith(invokeScope.error_code, invokeScope.error_msg);
        }
        if (interpreterProxy->failed()) {
            return 0;
        }
        if (!invokeScope.pop_called) {
            return failWith(PrimErrGenericFailure,
                            "primitive unit returned without calling llvmir_prim_pop_then_push or llvmir_prim_fail_for");
        }
        return interpreterProxy->methodReturnValue(resOop);
    });
}
ORC_ACCESSOR_DEPTH(primitiveInvokePrimitiveUnit);

static bool extractString(sqInt oop, std::string &out) {
    if (interpreterProxy->isImmediate(oop) || !interpreterProxy->isBytes(oop)) {
        return false;
    }
    sqInt byteStrCls = interpreterProxy->classString();
    sqInt strSuper = byteStrCls ? interpreterProxy->superclassOf(byteStrCls) : 0;
    sqInt checkCls = strSuper ? strSuper : byteStrCls;
    if (!interpreterProxy->isKindOfClass(oop, checkCls)) {
        return false;
    }
    return extractBytes(oop, out);
}

static bool extractExternalAddressU64(sqInt addrOop, uint64_t &outAddr, std::string &errOut) {
    outAddr = 0ULL;
    if (addrOop == interpreterProxy->nilObject()) {
        return true;
    }
    if (interpreterProxy->isIntegerObject(addrOop)) {
        sqInt val = interpreterProxy->integerValueOf(addrOop);
        if (val < 0) {
            errOut = "external symbol address must be non-negative";
            return false;
        }
        outAddr = static_cast<uint64_t>(val);
        return true;
    }
    if (interpreterProxy->isImmediate(addrOop)) {
        errOut = "invalid immediate external symbol address";
        return false;
    }
    sqInt cls = interpreterProxy->fetchClassOf(addrOop);
    if (cls == interpreterProxy->classLargePositiveInteger()) {
        sqInt sz = interpreterProxy->byteSizeOf(addrOop);
        const auto *bytes = static_cast<const uint8_t *>(
            interpreterProxy->firstIndexableField(addrOop));
        if (sz <= 0 || !bytes) {
            errOut = "invalid LargePositiveInteger address";
            return false;
        }
        for (sqInt i = 8; i < sz; ++i) {
            if (bytes[i] != 0U) {
                errOut = "external symbol address exceeds 64-bit unsigned range";
                return false;
            }
        }
        uint64_t v = 0ULL;
        sqInt limit = std::min<sqInt>(sz, 8);
        for (sqInt i = 0; i < limit; ++i) {
            v |= static_cast<uint64_t>(bytes[i]) << (8 * i);
        }
        outAddr = v;
        return true;
    }
    if (interpreterProxy->isBytes(addrOop)
     && (cls == interpreterProxy->classByteArray()
      || interpreterProxy->isKindOfClass(addrOop, interpreterProxy->classExternalAddress()))) {
        sqInt sz = interpreterProxy->byteSizeOf(addrOop);
        const void *ptr = interpreterProxy->firstIndexableField(addrOop);
        if (sz != static_cast<sqInt>(sizeof(uint64_t)) || !ptr) {
            errOut = "ByteArray/ExternalAddress external symbol address must be exactly 8 bytes";
            return false;
        }
        uint64_t v = 0ULL;
        std::memcpy(&v, ptr, sizeof(uint64_t));
        outAddr = v;
        return true;
    }
    errOut = "address must be a non-negative 64-bit Integer, 8-byte ByteArray/ExternalAddress, or 0/nil";
    return false;
}

/* 34. primitiveRegisterExternalSymbol (2 args: symNameString, addressObj) -> Boolean */
ORC_EXPORT(sqInt)
primitiveRegisterExternalSymbol(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();
        if (interpreterProxy->methodArgumentCount() != 2) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }
        if (!ensureJIT()) {
            return failWithCurrent(PrimErrGenericFailure);
        }

        sqInt nameOop = interpreterProxy->stackValue(1);
        sqInt addrOop = interpreterProxy->stackValue(0);

        std::string symName;
        if (!extractString(nameOop, symName)) {
            return failWith(PrimErrBadArgument, "symbol name must be a String");
        }
        std::string nameErr;
        if (!validateSymbolNameCharacters(symName, "external symbol", nameErr)) {
            return failWith(PrimErrBadArgument, nameErr);
        }
        if (llvm::StringRef(symName).starts_with("__pharo_orc_")) {
            return failWith(PrimErrBadArgument,
                            "reserved internal symbol prefix '__pharo_orc_': " + symName);
        }
        if (isProtectedBuiltinExternSymbol(symName)
         || g_allowed_extern_syms.count(symName) != 0) {
            return failWith(PrimErrBadArgument,
                            "cannot override built-in allowed symbol: " + symName);
        }

        uint64_t addr = 0ULL;
        std::string addrErr;
        if (!extractExternalAddressU64(addrOop, addr, addrErr)) {
            return failWith(PrimErrBadArgument, addrErr);
        }

        if (!g_custom_extern_dylib) {
            return failWith(PrimErrGenericFailure, "custom extern JITDylib unavailable");
        }

        auto it = g_custom_extern_trackers.find(symName);
        if (it != g_custom_extern_trackers.end()) {
            if (it->second) {
                llvm::consumeError(it->second->remove());
            }
            g_custom_extern_trackers.erase(it);
        }

        if (addr == 0ULL) {
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }

        llvm::orc::ResourceTrackerSP rt = g_custom_extern_dylib->createResourceTracker();
        llvm::orc::SymbolMap symMap;
        symMap[g_jit->mangleAndIntern(symName)] = llvm::orc::ExecutorSymbolDef(
            llvm::orc::ExecutorAddr(addr),
            llvm::JITSymbolFlags::Exported);
        if (llvm::Error err = g_custom_extern_dylib->define(
                llvm::orc::absoluteSymbols(std::move(symMap)), rt)) {
            llvm::consumeError(rt->remove());
            return failWith(PrimErrGenericFailure,
                            "Failed to define custom external symbol '" + symName + "': " +
                            llvm::toString(std::move(err)));
        }
        g_custom_extern_trackers[symName] = std::move(rt);
        g_last_error.clear();
        return interpreterProxy->methodReturnBool(1);
    });
}
ORC_ACCESSOR_DEPTH(primitiveRegisterExternalSymbol);

/* 35. primitiveLoadLibrary (1 arg: pathStringOrNil) -> Boolean */
ORC_EXPORT(sqInt)
primitiveLoadLibrary(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        tryReclaimRetired();
        if (interpreterProxy->methodArgumentCount() != 1) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }
        if (!ensureJIT()) {
            return failWithCurrent(PrimErrGenericFailure);
        }

        sqInt pathOop = interpreterProxy->stackValue(0);
        if (pathOop == interpreterProxy->nilObject()) {
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }

        std::string path;
        if (!extractString(pathOop, path)) {
            return failWith(PrimErrBadArgument, "library path must be a String or nil");
        }
        if (path.empty()) {
            g_last_error.clear();
            return interpreterProxy->methodReturnBool(1);
        }
        if (path.find('\0') != std::string::npos) {
            return failWith(PrimErrBadArgument, "library path contains embedded NUL byte");
        }

        (void)dlerror();
        void *dlh = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!dlh) {
            const char *dlErr = dlerror();
            return failWith(PrimErrGenericFailure,
                            "dlopen failed for '" + path + "': " +
                            (dlErr ? dlErr : "unknown error"));
        }

        for (auto it = g_loaded_libraries.begin(); it != g_loaded_libraries.end(); ++it) {
            if (it->dl_handle == dlh) {
                LoadedLibEntry existing = std::move(*it);
                g_loaded_libraries.erase(it);
                g_loaded_libraries.push_back(std::move(existing));
                (void)dlclose(dlh);
                g_last_error.clear();
                return interpreterProxy->methodReturnBool(1);
            }
        }

        auto libJDExp = g_jit->createJITDylib("__pharo_lib_" + std::to_string(++g_next_lib_id));
        if (!libJDExp) {
            /* Keep dlh open (never dlclose to refcount 0 after constructors may have run). */
            return failWith(PrimErrGenericFailure,
                            "Failed to create library JITDylib: " +
                            llvm::toString(libJDExp.takeError()));
        }
        llvm::orc::JITDylib &libJD = *libJDExp;
        llvm::sys::DynamicLibrary dynLib(dlh);
        libJD.addGenerator(std::make_unique<llvm::orc::DynamicLibrarySearchGenerator>(
            dynLib, g_jit->getDataLayout().getGlobalPrefix()));
        g_loaded_libraries.push_back(LoadedLibEntry{ dlh, std::move(path), &libJD });
        g_last_error.clear();
        return interpreterProxy->methodReturnBool(1);
    });
}
ORC_ACCESSOR_DEPTH(primitiveLoadLibrary);

static bool isExplicitSupportedFormatToken(llvm::StringRef tok) {
    return tok.equals_insensitive("elf")
        || tok.equals_insensitive("macho")
        || tok.equals_insensitive("coff");
}

static bool isSafeToNormalizeObjectTriple(llvm::StringRef tripleStr) {
    llvm::SmallVector<llvm::StringRef, 6> parts;
    tripleStr.split(parts, '-');
    if (parts.empty() || parts.size() > 5) {
        return false;
    }
    bool hasFirmware = false;
    bool hasApple = false;
    for (llvm::StringRef part : parts) {
        if (part.empty()) {
            return false;
        }
        if (part.starts_with_insensitive("shadermodel")
         || part.starts_with_insensitive("spirv")
         || part.starts_with_insensitive("dxcontainer")
         || part.starts_with_insensitive("vulkan")) {
            return false;
        }
        if (part.starts_with_insensitive("firmware")) {
            hasFirmware = true;
        }
        if (part.equals_insensitive("apple")) {
            hasApple = true;
        }
    }
    if (hasFirmware && !hasApple) {
        return false;
    }
    if (parts.size() == 5 && !isExplicitSupportedFormatToken(parts[4])) {
        return false;
    }

    llvm::Triple rawTriple(tripleStr);
    if (!rawTriple.isOSBinFormatELF()
     && !rawTriple.isOSBinFormatMachO()
     && !rawTriple.isOSBinFormatCOFF()) {
        return false;
    }
    if (parts.size() >= 4
     && rawTriple.getEnvironment() == llvm::Triple::UnknownEnvironment
     && !isExplicitSupportedFormatToken(parts[3])
     && !parts[3].equals_insensitive("unknown")) {
        return false;
    }
    if (rawTriple.getOSName().starts_with_insensitive("cygwin")
     || rawTriple.getOSName().starts_with_insensitive("mingw")) {
        llvm::StringRef rawEnv = rawTriple.getEnvironmentName();
        if (!rawEnv.empty() && !rawEnv.equals_insensitive("coff")) {
            return false;
        }
    }
    return true;
}

static bool isSupportedObjectTargetFormat(const llvm::Triple &targetTriple) {
    if (targetTriple.getOSName().starts_with_insensitive("spirv")
     || targetTriple.getOSName().starts_with_insensitive("dxcontainer")
     || targetTriple.getEnvironmentName().starts_with_insensitive("spirv")
     || targetTriple.getEnvironmentName().starts_with_insensitive("dxcontainer")) {
        return false;
    }

    const llvm::Triple::EnvironmentType env = targetTriple.getEnvironment();
    if (targetTriple.hasEnvironment()
     && env == llvm::Triple::UnknownEnvironment
     && !isExplicitSupportedFormatToken(targetTriple.getEnvironmentName())) {
        return false;
    }

    if (targetTriple.isOSBinFormatCOFF()) {
        if (targetTriple.isOSWindows()) {
            switch (env) {
                case llvm::Triple::UnknownEnvironment:
                case llvm::Triple::MSVC:
                case llvm::Triple::GNU:
                case llvm::Triple::Cygnus:
                case llvm::Triple::Itanium:
                case llvm::Triple::CoreCLR:
                    return true;
                default:
                    return false;
            }
        }
        if (targetTriple.getOS() == llvm::Triple::UEFI) {
            return env == llvm::Triple::UnknownEnvironment
                || env == llvm::Triple::MSVC;
        }
        return false;
    }

    if (targetTriple.isOSBinFormatMachO()) {
        if (!targetTriple.isOSDarwin()) {
            return false;
        }
        switch (env) {
            case llvm::Triple::UnknownEnvironment:
            case llvm::Triple::Simulator:
            case llvm::Triple::MacABI:
                return true;
            default:
                return false;
        }
    }

    if (targetTriple.isOSBinFormatELF()) {
        if (targetTriple.isOSDarwin()) {
            return false;
        }
        bool osAllowed = false;
        switch (targetTriple.getOS()) {
            case llvm::Triple::UnknownOS: {
                llvm::StringRef osName = targetTriple.getOSName();
                osAllowed = osName.empty()
                         || osName.equals_insensitive("unknown")
                         || osName.equals_insensitive("none")
                         || osName.equals_insensitive("elf");
                break;
            }
            case llvm::Triple::Linux:
            case llvm::Triple::FreeBSD:
            case llvm::Triple::KFreeBSD:
            case llvm::Triple::NetBSD:
            case llvm::Triple::OpenBSD:
            case llvm::Triple::DragonFly:
            case llvm::Triple::Solaris:
            case llvm::Triple::Fuchsia:
            case llvm::Triple::Haiku:
            case llvm::Triple::Hurd:
            case llvm::Triple::Managarm:
            case llvm::Triple::Serenity:
            case llvm::Triple::HermitCore:
            case llvm::Triple::RTEMS:
            case llvm::Triple::LiteOS:
            case llvm::Triple::PS4:
            case llvm::Triple::PS5:
                osAllowed = true;
                break;
            default:
                osAllowed = false;
                break;
        }
        if (!osAllowed) {
            return false;
        }
        switch (env) {
            case llvm::Triple::UnknownEnvironment:
            case llvm::Triple::GNU:
            case llvm::Triple::GNUT64:
            case llvm::Triple::GNUABIN32:
            case llvm::Triple::GNUABI64:
            case llvm::Triple::GNUEABI:
            case llvm::Triple::GNUEABIT64:
            case llvm::Triple::GNUEABIHF:
            case llvm::Triple::GNUEABIHFT64:
            case llvm::Triple::GNUF32:
            case llvm::Triple::GNUF64:
            case llvm::Triple::GNUSF:
            case llvm::Triple::GNUX32:
            case llvm::Triple::GNUILP32:
            case llvm::Triple::EABI:
            case llvm::Triple::EABIHF:
            case llvm::Triple::Android:
            case llvm::Triple::Musl:
            case llvm::Triple::MuslABIN32:
            case llvm::Triple::MuslABI64:
            case llvm::Triple::MuslEABI:
            case llvm::Triple::MuslEABIHF:
            case llvm::Triple::MuslF32:
            case llvm::Triple::MuslSF:
            case llvm::Triple::MuslX32:
            case llvm::Triple::LLVM:
            case llvm::Triple::OpenHOS:
            case llvm::Triple::Mlibc:
                return true;
            default:
                return false;
        }
    }

    return false;
}

/* 36. primitiveCompileObject (3 args: irString, tripleStringOrNil, optLevel) -> ByteArray */
ORC_EXPORT(sqInt)
primitiveCompileObject(void) {
    return runPrimitiveGuarded([&]() -> sqInt {
        static constexpr sqInt kMaxObjectIRBytes = 4 * 1024 * 1024;
        tryReclaimRetired();
        if (interpreterProxy->methodArgumentCount() != 3) {
            return failWith(PrimErrBadNumArgs, "Bad argument count");
        }
        if (!g_vm_iface) {
            return failWith(PrimErrUnsupported, "VM ORC interface not available");
        }
        if (g_llvm_poisoned.load(std::memory_order_acquire)) {
            return failWith(PrimErrUnsupported,
                            "LLVMOrcPlugin is poisoned after an LLVM fatal error; restart the VM");
        }
        if (!g_enabled.load(std::memory_order_acquire)) {
            return failWith(PrimErrNoModification,
                            "LLVMOrcPlugin disabled (call primitiveEnable: true or set PHARO_LLVM_ORC=1)");
        }

        sqInt irOop = interpreterProxy->stackValue(2);
        sqInt tripleOop = interpreterProxy->stackValue(1);
        sqInt optOop = interpreterProxy->stackValue(0);

        if (!interpreterProxy->isIntegerObject(optOop)) {
            return failWith(PrimErrBadArgument, "optLevel must be a SmallInteger (0..3)");
        }
        sqInt optLevel = interpreterProxy->integerValueOf(optOop);
        if (optLevel < 0 || optLevel > 3) {
            return failWith(PrimErrBadArgument, "optLevel must be in range 0..3");
        }

        if (interpreterProxy->isImmediate(irOop) || !interpreterProxy->isBytes(irOop)) {
            return failWith(PrimErrBadArgument, "IR source must be a non-empty String");
        }
        sqInt byteStrCls = interpreterProxy->classString();
        sqInt strSuper = byteStrCls ? interpreterProxy->superclassOf(byteStrCls) : 0;
        sqInt checkCls = strSuper ? strSuper : byteStrCls;
        if (!interpreterProxy->isKindOfClass(irOop, checkCls)) {
            return failWith(PrimErrBadArgument, "IR source must be a String");
        }
        sqInt rawIrSize = interpreterProxy->byteSizeOf(irOop);
        if (rawIrSize <= 0) {
            return failWith(PrimErrBadArgument, "IR source must be non-empty");
        }
        if (rawIrSize > kMaxObjectIRBytes) {
            return failWith(PrimErrLimitExceeded, "IR source exceeds 4 MB limit");
        }
        std::string irBytes;
        if (!extractString(irOop, irBytes) || irBytes.empty()) {
            return failWith(PrimErrBadArgument, "IR source must be a non-empty String");
        }
        if (irBytes.find('\0') != std::string::npos) {
            return failWith(PrimErrBadArgument, "IR source contains embedded NUL byte");
        }

        std::string tripleStr;
        if (tripleOop != interpreterProxy->nilObject()) {
            if (!extractString(tripleOop, tripleStr)) {
                return failWith(PrimErrBadArgument, "target triple must be a String or nil");
            }
            if (tripleStr.size() > 256U) {
                return failWith(PrimErrBadArgument, "target triple exceeds 256-byte limit");
            }
            for (char c : tripleStr) {
                unsigned char uc = static_cast<unsigned char>(c);
                if (uc < 0x20U || uc == 0x7FU) {
                    return failWith(PrimErrBadArgument,
                                    "target triple contains forbidden control character");
                }
            }
        }

        if (!ensureJIT() || !g_jtmb.has_value()) {
            return failWithCurrent(PrimErrGenericFailure);
        }

        std::string llvmError; /* outlives ctx */
        auto ctx = std::make_unique<llvm::LLVMContext>();
        ctx->setDiagnosticHandler(std::make_unique<CompileDiagnosticHandler>(llvmError));

        llvm::SMDiagnostic diag;
        std::unique_ptr<llvm::Module> M = llvm::parseAssemblyString(
            llvm::StringRef(irBytes.data(), irBytes.size()), diag, *ctx);
        if (!M) {
            std::string diagStr;
            llvm::raw_string_ostream os(diagStr);
            diag.print("compile_object", os, /*ShowColors=*/false);
            os.flush();
            return failWith(PrimErrBadArgument, diagStr);
        }

        {
            std::string secErr;
            if (!validateObjectModuleSecurity(*M, g_jit->getDataLayout(), secErr)) {
                return failWith(PrimErrBadArgument, secErr);
            }
        }

        {
            std::string verStr;
            llvm::raw_string_ostream verOS(verStr);
            if (llvm::verifyModule(*M, &verOS)) {
                verOS.flush();
                return failWith(PrimErrBadArgument, "input IR verification failed: " + verStr);
            }
        }

        const llvm::Triple hostTriple = g_jtmb->getTargetTriple();
        if (!tripleStr.empty()) {
            llvm::Triple rawTriple(tripleStr);
            if (!rawTriple.isArch64Bit()
             || rawTriple.getArch() == llvm::Triple::UnknownArch
             || rawTriple.getArch() != hostTriple.getArch()) {
                return failWith(PrimErrUnsupported,
                                "target '" + tripleStr +
                                "' not registered in host LLVMOrcPlugin");
            }
            if (!isSafeToNormalizeObjectTriple(tripleStr)) {
                return failWith(PrimErrUnsupported,
                                "unsupported target object format for host backend: " +
                                tripleStr);
            }
        }
        llvm::Triple targetTriple(
            tripleStr.empty() ? hostTriple.str() : llvm::Triple::normalize(tripleStr));
        if (!targetTriple.isArch64Bit()
         || targetTriple.getArch() == llvm::Triple::UnknownArch
         || targetTriple.getArch() != hostTriple.getArch()) {
            return failWith(PrimErrUnsupported,
                            "target '" + (tripleStr.empty() ? targetTriple.str() : tripleStr) +
                            "' not registered in host LLVMOrcPlugin");
        }
        if (!isSupportedObjectTargetFormat(targetTriple)) {
            return failWith(PrimErrUnsupported,
                            "unsupported target object format for host backend: " +
                            (tripleStr.empty() ? targetTriple.str() : tripleStr));
        }

        llvm::CodeGenOptLevel cgOpt = llvm::CodeGenOptLevel::Default;
        switch (optLevel) {
            case 0:
                cgOpt = llvm::CodeGenOptLevel::None;
                break;
            case 1:
                cgOpt = llvm::CodeGenOptLevel::Less;
                break;
            case 2:
                cgOpt = llvm::CodeGenOptLevel::Default;
                break;
            default:
                cgOpt = llvm::CodeGenOptLevel::Aggressive;
                break;
        }

        std::string lookupErr;
        const llvm::Target *target = llvm::TargetRegistry::lookupTarget(targetTriple, lookupErr);
        if (!target) {
            return failWith(PrimErrUnsupported,
                            "target '" + targetTriple.str() +
                            "' not registered in host LLVMOrcPlugin: " + lookupErr);
        }
        std::string cpuStr;
        std::string featuresStr;
        if (tripleStr.empty()) {
            cpuStr = g_jtmb->getCPU();
            featuresStr = g_jtmb->getFeatures().getString();
        } else {
            cpuStr = targetTriple.isX86()
                ? "x86-64"
                : ((targetTriple.isOSDarwin() && targetTriple.isAArch64()) ? "apple-m1" : "generic");
            featuresStr.clear();
        }
        std::unique_ptr<llvm::TargetMachine> TM(
            target->createTargetMachine(targetTriple, cpuStr, featuresStr,
                                        llvm::TargetOptions(), llvm::Reloc::PIC_,
                                        /*CM=*/std::nullopt, cgOpt, /*JIT=*/false));
        if (!TM) {
            return failWith(PrimErrUnsupported,
                            "Target::createTargetMachine failed for '" +
                            targetTriple.str() + "'");
        }

        M->setTargetTriple(targetTriple);
        M->setDataLayout(TM->createDataLayout());

        std::string optErr;
        if (!runOptimizationPasses(*M, *TM, static_cast<int>(optLevel),
                                   OrcPipelineMode::Default, /*hotColdSplit=*/false, optErr)) {
            return failWith(PrimErrGenericFailure, optErr);
        }
        if (compileAborted()) {
            return failWith(PrimErrGenericFailure, "compilation abandoned: the VM is shutting down");
        }
        if (!llvmError.empty()) {
            return failWith(PrimErrGenericFailure, "LLVM error during optimization: " + llvmError);
        }

        {
            std::string verStr;
            llvm::raw_string_ostream verOS(verStr);
            if (llvm::verifyModule(*M, &verOS)) {
                verOS.flush();
                return failWith(PrimErrGenericFailure, "post-opt IR verification failed: " + verStr);
            }
        }

        llvm::SmallVector<char, 0> objVec;
        {
            llvm::raw_svector_ostream objOS(objVec);
            llvm::legacy::PassManager codegenPM;
            if (TM->addPassesToEmitFile(codegenPM, objOS, nullptr,
                                        llvm::CodeGenFileType::ObjectFile)) {
                return failWith(PrimErrUnsupported,
                                "TargetMachine cannot emit relocatable object file for '" +
                                targetTriple.str() + "'");
            }
            codegenPM.run(*M);
        }
        if (compileAborted()) {
            return failWith(PrimErrGenericFailure, "compilation abandoned: the VM is shutting down");
        }
        if (!llvmError.empty()) {
            return failWith(PrimErrGenericFailure, "LLVM error during object emission: " + llvmError);
        }
        if (objVec.empty()) {
            return failWith(PrimErrGenericFailure, "TargetMachine emitted empty object file");
        }

        sqInt outBytesOop = interpreterProxy->instantiateClassindexableSize(
            interpreterProxy->classByteArray(), static_cast<sqInt>(objVec.size()));
        if (!outBytesOop) {
            return failWith(PrimErrNoMemory, "VM ByteArray allocation failed");
        }
        std::memcpy(interpreterProxy->firstIndexableField(outBytesOop),
                    objVec.data(), objVec.size());
        g_last_error.clear();
        return interpreterProxy->methodReturnValue(outBytesOop);
    });
}
ORC_ACCESSOR_DEPTH(primitiveCompileObject);
