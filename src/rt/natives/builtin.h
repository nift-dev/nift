#pragma once
// Built-in natives of Runtime 2.0 (CP14): the call convention every built-in
// family shares and the static description the compiler binds against.
//
// Call convention (docs/runtime-2/checkpoints/cp14-builtins-design.md):
//   * A native is a plain function over typed rt::Values. Methods receive the
//     receiver as args[0]; the declared arguments follow. There is no source
//     text, no re-parsing and no string conversion of arguments.
//   * Arguments are borrowed for the duration of the call. A pure native never
//     mutates them and never keeps a reference into them after it returns
//     (CP09 reference contract). Results are built in fresh values and stored
//     into `out` last, so `out` may alias an argument register.
//   * Status::Error is a program error: `error` holds legacy's message, the VM
//     reports it at the call's source offset (CP12 error path, StopReason::
//     Error). Status::Internal means the native met an argument the compiler
//     promised it would never pass (a compiler defect; exit 70, never guessed).
//     Status::Memory means the heap budget in the context was exceeded while
//     building the result (the VM's memory_exceeded path).
//     Status::Recoverable (CP15) is a program error legacy raises as a
//     *catchable* Error value (e.g. `validate` rejecting an instance:
//     code "schema.rejected"); `error` holds the message and
//     recoverable_code(id) names the code. Until CP13's try/catch the VM treats
//     it as Error (uncaught legacy behaviour is identical).
//     Status::Limit (CP15 review R2) is a fatal, uncatchable resource-limit
//     error, code "limit.exceeded" (D-022/D-025), e.g. a value nested deeper
//     than 512 levels given to validate.
//   * Every heap object a native creates goes through the CP09 constructors
//     (make_string, make_array, array_push, object_set), so the live-heap total
//     stays exact (heap_account.h).
#include "rt/handles/native_access.h"
#include "rt/host/host_call.h"
#include "rt/host/environment.h"
#include "rt/value.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace nift::rt {
class TransferProtoMap;
struct ParallelTaskRecord;
struct TaskState;
class ParallelRuntime;
struct Proto;
}

namespace nift::rt::natives {

enum class Status : std::uint8_t { Ok, Error, Internal, Memory, Recoverable, Limit };

// Per-call context. heap_limit bounds the live heap the native may grow to;
// kNoHeapLimit (the default, for unit tests and host calls without a budget)
// disables the check. 0 means no room at all: the VM passes 0 when its
// register and frame stacks already use the whole budget (C3 follow-up: 0 used
// to mean "disabled", so such calls ran unchecked).
struct Context {
    static constexpr std::size_t kNoHeapLimit = static_cast<std::size_t>(-1);
    std::size_t heap_limit = kNoHeapLimit;
    host::HostCallEnv host;  // trace/path policy; no observer for standalone scripts
    handles::HandleAccess handles;  // CP17: table + execution context for handle natives
    // R4: the running VM's code map and global window, for a non-JSON inject
    // that executes against the caller's live lexical environment.
    const std::vector<const Proto*>* caller_protos = nullptr;
    std::vector<Value>* caller_globals = nullptr;
    const std::vector<std::uint8_t>* caller_global_ready = nullptr;
    const std::vector<const void*>* child_callable_codes = nullptr;
    std::vector<const void*>* caller_owned_containers = nullptr;
    const std::vector<Value>* injection_roots = nullptr;
    // CP23: the current isolate's wire map, its shared task record, and the
    // owner token (recursive-lock identity) used by shared built-ins.
    const TransferProtoMap* protos = nullptr;
    std::shared_ptr<ParallelTaskRecord> task;
    std::shared_ptr<TaskState> task_state;  // R11: local or parallel task cancellation facade
    const ParallelRuntime* parallel = nullptr;  // C141 (D-085): this VM's runtime (the root's too): its fatal limit
    std::uint64_t owner_token = 0;
    // N1: the code of the failing HostCall in this call (empty when the native
    // has no HostCall, e.g. validate's schema.rejected).
    std::string host_error_code;
    const host::Environment* environment = nullptr;  // borrowed invocation service
    // Output-order repair (D-072 #1, D-073 #3): the VM's output sink for natives that write program output (cat),
    // publication of the VM's pending output before an operation on the process's own stdout or stderr, and whether
    // the call runs in a worker (a thread() or async() task), which may not open a std-stream handle.
    void* vm = nullptr;
    void (*emit)(void* vm, std::string_view bytes) = nullptr;
    void (*publish)(void* vm) = nullptr;
    bool in_worker = false;
    // Entry-script run(): legacy's historical process-group/exec reporting.
    bool process_legacy = false;
    void publish_output() const { if (publish) publish(vm); }
    // Natives that build results proportional to more than their inputs check
    // the budget every kBudgetStride items.
    static constexpr std::size_t kBudgetStride = 1024;
    bool over_budget() const noexcept;
};

using NativeFn = Status (*)(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                            std::string& error);

// Kind sets the compiler's kind inference uses (CP12 rt/infer.h bit layout:
// null, bool, integral number, non-integral number, string, array, object),
// plus bytes (CP15), which CP12's 8-bit set has no bit for (its 0x80 is
// Unknown): wiring CP15 widens CP12's set (design record cp15, W8).
// Duplicated here, not included, so CP14 does not depend on CP12's in-flight
// headers; the wiring patch static_asserts that both layouts agree.
using KindSet = std::uint32_t;
inline constexpr KindSet kNull = 1u << 0;
inline constexpr KindSet kBool = 1u << 1;
inline constexpr KindSet kInt = 1u << 2;
inline constexpr KindSet kFrac = 1u << 3;
inline constexpr KindSet kString = 1u << 4;
inline constexpr KindSet kArray = 1u << 5;
inline constexpr KindSet kObject = 1u << 6;
inline constexpr KindSet kNumber = kInt | kFrac;
inline constexpr KindSet kScalar = kNull | kBool | kNumber | kString;
inline constexpr KindSet kBytes = 1u << 7;
// CP17 W13: handle family (bit 11) and its file/stream refinements. Handles
// are not part of kAny: a native family must opt in explicitly.
inline constexpr KindSet kHandle = 1u << 11;
inline constexpr KindSet kFile = kHandle | (1u << 12);
inline constexpr KindSet kStream = kHandle | (1u << 13);
inline constexpr KindSet kAny = 0xff;
// CP23: shared concurrency handle families (registry-backed, outside isolate
// heaps). Like kHandle they are not part of kAny.
inline constexpr KindSet kMutex = 1u << 16;
inline constexpr KindSet kAtomicInt = 1u << 17;
inline constexpr KindSet kAtomicBool = 1u << 18;
inline constexpr KindSet kAtomic = kAtomicInt | kAtomicBool;
inline constexpr KindSet kChannel = 1u << 19;
// Weekend collections (D-063): map, set and stack values. Outside kAny like
// the handle families: a native family opts in explicitly.
inline constexpr KindSet kMap = 1u << 20;
inline constexpr KindSet kSet = 1u << 21;
inline constexpr KindSet kStack = 1u << 22;
// R2: process handle refinements (the compiler's inferred kinds use the same
// bits: rt/infer.h kKindCommand/kKindProcess).
inline constexpr KindSet kCommand = kHandle | (1u << 24);
inline constexpr KindSet kProcess = kHandle | (1u << 25);

// The receiver a built-in is called on: a method of a string, array,
// object, number, bool or null, a method of any value (Any: the presentation
// methods), or a free function (None).
enum class Receiver : std::uint8_t {
    None, String, Array, Object, Number, Bool, Null, Any, Bytes, File, Stream, Mutex, Atomic, Channel,
    Map, Set, Stack,  // D-063
    Command, Process  // R2
};

// How the result kinds follow from the argument kinds (for kind inference).
enum class ResultRule : std::uint8_t {
    Fixed,        // `result`
    ElementOf,    // an element of the receiver array (array element kinds)
    ElementsOf,   // an array of the receiver's elements
    MemberOf,     // a member of the receiver object, or the default argument
    Merged,       // an object made from the receiver's and the argument's members
    Selected,     // one of the arguments, or an element of the single array argument
};

enum class BuiltinId : std::uint16_t {
#define NIFT_RT_BUILTIN(id, name, receiver, min, max, result, rule, may_fail, guard) id,
#include "rt/natives/builtin_list.inc"
#undef NIFT_RT_BUILTIN
    Count
};

struct BuiltinSpec {
    BuiltinId id;
    std::string_view name;
    Receiver receiver;
    std::uint8_t min_args;  // declared arguments, receiver excluded
    std::uint8_t max_args;  // 255 = variadic
    KindSet result;         // possible result kinds (ResultRule::Fixed)
    ResultRule rule;
    bool may_fail;          // can stop the program with a legacy error for some valid argument
    std::uint32_t guard;    // instruction-guard target per call (fixed part), see the design record
    NativeFn fn;
};

inline constexpr std::uint8_t kVariadic = 255;

// R1: per-native argument-evaluation contracts shared by admission and the
// compiler lowering. An ordinary native evaluates every argument eagerly in
// source order (the fast window path). The helpers below name the natives
// whose legacy path validates an earlier operand before evaluating a later one,
// may skip a trailing argument, or resolves/validates path operands one at a
// time. The compiler lowers exactly these; every other native keeps the eager
// window.

// Arguments are evaluated one at a time and each is validated (including the
// receiver's own handle state) before the next is evaluated.
inline bool sequential_arguments(BuiltinId id) {
    switch (id) {
        case BuiltinId::FnRange:
        case BuiltinId::StrSubstr:
        case BuiltinId::ArrSlice:
        case BuiltinId::BytesSlice:
        case BuiltinId::HostSetenv:
        case BuiltinId::HostUnsetenv:
        case BuiltinId::FnMinify:
        case BuiltinId::FileInsert:
        case BuiltinId::FileInsertBefore:
        case BuiltinId::FileInsertAfter:
        case BuiltinId::FileReplace:
        case BuiltinId::FileReplaceOnce:
            return true;
        default:
            return false;
    }
}

// The trailing argument is evaluated only when the receiver/key misses.
inline bool lazy_default_argument(BuiltinId id) { return id == BuiltinId::ObjGet; }

// Path operands are evaluated and validated (type, authority, glob) one at a
// time; the operation runs only after every operand has been staged.
inline bool staged_path_arguments(BuiltinId id) {
    return id == BuiltinId::HostRemove || id == BuiltinId::HostRm || id == BuiltinId::HostCp ||
           id == BuiltinId::HostCopy || id == BuiltinId::HostMv || id == BuiltinId::HostMove;
}

// Staged-path operation tag: 0 remove, 1 copy, 2 move.
inline std::uint8_t staged_path_operation(BuiltinId id) {
    switch (id) {
        case BuiltinId::HostRemove: case BuiltinId::HostRm: return 0;
        case BuiltinId::HostCp: case BuiltinId::HostCopy: return 1;
        case BuiltinId::HostMv: case BuiltinId::HostMove: return 2;
        default: return 0xff;
    }
}

// Validates one staged argument of a sequential native. `receiver` is the
// method receiver (null for a free function); `index` is the source argument
// index, or kReceiverArg for the receiver's own state. Declared in
// native_contract.h.
inline constexpr std::uint32_t kReceiverArg = 0xffffffffu;

// Classify Host effects for admission, linked units and worker blocking
// compensation. The last-ID check requires a deliberate decision for each
// appended group without moving existing instruction IDs.
static_assert(static_cast<std::uint16_t>(BuiltinId::FnSame) + 1 ==
                  static_cast<std::uint16_t>(BuiltinId::StreamReadBytes));
static_assert(static_cast<std::uint16_t>(BuiltinId::StreamExtractValue) + 1 ==
                  static_cast<std::uint16_t>(BuiltinId::FnMinify));
static_assert(static_cast<std::uint16_t>(BuiltinId::FnMinify) + 1 ==
                  static_cast<std::uint16_t>(BuiltinId::FileWriteVal));
static_assert(static_cast<std::uint16_t>(BuiltinId::NativeFamilyCheck) + 1 ==
                  static_cast<std::uint16_t>(BuiltinId::Count),
              "builtin_list.inc: update this assert when appending built-ins");
inline constexpr bool host_builtin(BuiltinId id) {
    return (id >= BuiltinId::HostOpen && id <= BuiltinId::StreamEof) ||
           id == BuiltinId::StreamReadBytes || id == BuiltinId::StreamReadAllBytes ||
           id == BuiltinId::StreamReadVal || id == BuiltinId::StreamWriteVal || id == BuiltinId::StreamInsert ||
           id == BuiltinId::StreamExtractValue || id == BuiltinId::FileWriteVal || id == BuiltinId::FileReadVal ||
           id == BuiltinId::FileAppend || id == BuiltinId::FilePrepend || id == BuiltinId::FileInsert ||
           id == BuiltinId::FileInsertBefore || id == BuiltinId::FileInsertAfter ||
           id == BuiltinId::FileReplace || id == BuiltinId::FileReplaceOnce ||
           id == BuiltinId::FreeRead || id == BuiltinId::Inject || id == BuiltinId::InjectPrepare ||
           id == BuiltinId::InjectEval ||
           (id >= BuiltinId::ProcessCmd && id <= BuiltinId::ProcessCmdRun) ||
           id == BuiltinId::ProcessCheck || id == BuiltinId::ProcessRun || id == BuiltinId::ProcessRunStdout ||
           id == BuiltinId::PathStageAdd || id == BuiltinId::PathStageCommit;
}

// The whole table, indexed by BuiltinId.
const BuiltinSpec& builtin_spec(BuiltinId id);
std::size_t builtin_count();
// Compile-time lookup by receiver and name; nullptr if CP14 has no native for
// it (the compiler then refuses the unit, as today).
const BuiltinSpec* find_builtin(Receiver receiver, std::string_view name);
// The error code of a Status::Recoverable result of `id` ("schema.rejected"
// for validate); empty for built-ins that never return Recoverable.
std::string_view recoverable_code(BuiltinId id);
// True when `code` is the recoverable code of any built-in, or of a handle
// status classed Recoverable (handle_code_recoverable, D-035). Derived from
// recoverable_code and handle_error_class; no second classification table.
bool is_recoverable_code(std::string_view code);

// B4 (rt/op_admission.h): the natives family a run-time receiver belongs to
// (Receiver::None for a kind no method family takes), and the native of the
// same name as `spec` for receiver family `family` (spec itself when it is of
// that family), or nullptr. Both are table lookups (no name comparison).
Receiver receiver_of(const Value& value) noexcept;
const BuiltinSpec* dispatch_sibling(const BuiltinSpec& spec, Receiver family) noexcept;
inline constexpr std::size_t kReceiverCount = static_cast<std::size_t>(Receiver::Process) + 1;
// The dispatch precondition's fast test: bit k set when a value of rt::Kind k
// may be a receiver of `id`'s family; kAcceptSubkind: the family is one sub-kind
// of a Collection or Handle value (receiver_of decides). 0: no receiver (a free
// function or a method of any value).
inline constexpr std::uint32_t kAcceptSubkind = 1u << 31;
std::uint32_t receiver_accept(const BuiltinSpec& spec) noexcept;

// Calls the native. Each native checks its own arity and reports legacy's
// per-function message ("split: expected one delimiter", "<m>: expected no
// arguments", ...); min_args/max_args are for the compiler.
Status call_builtin(const BuiltinSpec& spec, const Context& context, const Value* args, std::uint32_t argc,
                    Value& out, std::string& error);

} // namespace nift::rt::natives
