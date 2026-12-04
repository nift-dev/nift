#include "rt/vm_builtin.h"
#include "rt/parallel_task.h"
#include "rt/vm_coro.h"
#include <atomic>

#include "FileSystem.h"
#include "HostTrace.h"

#include "rt/native.h"
#include "rt/error.h"
#include "rt/natives/builtin.h"
#include "rt/shared_state.h"
#include "rt/shared_atomic.h"
#include "rt/op_admission.h"

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <thread>
#include <utility>

// The VM's call into the CP14 built-in natives (CallNative with an id from
// kFirstBuiltin on): off the hot path, like every CallNative (Vm::cold).

namespace nift::rt {

namespace {
namespace fs = std::filesystem;

// B1: the opt-in NIFT_FS_ROOT policy, built once from the same canonical
// invocation setting legacy's Parser reads. No root means unrestricted.
const host::PathPolicy& vm_path_policy() {
    static const host::PathPolicy policy = [] {
        host::PathPolicy result;
        const char* configured = std::getenv("NIFT_FS_ROOT");
        if (!configured || !*configured) return result;
        std::error_code error;
        fs::path root = fs::absolute(configured, error).lexically_normal();
        if (!error) {
            const fs::path canonical = fs::weakly_canonical(root, error);
            if (!error) root = canonical.lexically_normal();
        }
        const fs::path root_copy = root;
#if !defined(NIFT_HOST_MUTANT) || NIFT_HOST_MUTANT != 5
        result.allow = [root_copy](const fs::path& candidate, std::string& reason) {
            if (filesystem::path_within(root_copy, candidate)) return true;
            reason = "path escapes configured filesystem root: " + candidate.generic_string();
            return false;
        };
#else
        (void)root_copy;
#endif
        return result;
    }();
    return policy;
}
} // namespace

namespace {
bool blocking_host(natives::BuiltinId id) {
    if (!natives::host_builtin(id)) return false;
    switch (id) {
        case natives::BuiltinId::HostEpoch:
        case natives::BuiltinId::HostGetenv: case natives::BuiltinId::HostOs:
        case natives::BuiltinId::HostArch: case natives::BuiltinId::HostPlatform:
        case natives::BuiltinId::HostHardwareConcurrency: return false;
        default: return true;
    }
}
}

namespace {
// B4: a Dynamic site whose receiver family has no native of that name: the
// admission table's failure (text and error class from rt/op_admission.cpp).
bool dispatch_failed(const Instr& in, const Proto* proto, const natives::BuiltinSpec& spec,
                     natives::Receiver actual, const Value& receiver, Fault& fault) {
    DispatchFailure failure = tagged_dispatch_failure(receiver, actual, spec.name);
    if (failure == DispatchFailure::Refuse || failure == DispatchFailure::None) {
        // Not admitted for this family: the inference let a kind through.
        note_dispatch_defect();
        failure = DispatchFailure::Unsupported;
    }
    const Note* note = proto->note(static_cast<std::size_t>(&in - proto->code.data()));
    std::string message =
        dispatch_failure_message(failure, spec.name, note ? std::string_view(note->text) : "", &receiver);
#if defined(NIFT_B4_MUTANT) && NIFT_B4_MUTANT == 5
    return raise(fault, StopReason::Internal, std::move(message));  // A5: the failure is internal (exit 70)
#endif
    fault.catchable = dispatch_failure_catchable(failure);
    return raise(fault, StopReason::Error, std::move(message));
}

// The dispatch precondition failed at a flagged site: select the native of
// the receiver's family, or raise the admission table's failure (nullptr).
// A family with neither is a defect (counted, fatal in checked builds; the
// table's Unsupported text is raised). Out of line, off the ordinary path.
[[gnu::noinline]] const natives::BuiltinSpec* redispatch(const Instr& in, const Proto* proto,
                                                         const natives::BuiltinSpec& spec, Value& receiver,
                                                         Fault& fault) {
    natives::Receiver actual = natives::receiver_of(receiver);
    // B4 (b4-dispatch.md 6, owner): interpolation shows an atomic by its
    // current value: one sequentially consistent load through the runtime's
    // atomic access (as print does), then that value's own to_string.
#if !(defined(NIFT_B4_MUTANT) && NIFT_B4_MUTANT == 13)  // A13: an atomic is not loaded (B0's error again)
    if (actual == natives::Receiver::Atomic && spec.name == "to_string") {  // rt-lint: allow-string-compare cold
        SharedOpError failure;
        Value loaded;
        if (!shared_atomic_load(receiver, loaded, failure)) {
            raise(fault, StopReason::Error, failure.message);
            return nullptr;
        }
        receiver = std::move(loaded);
        actual = natives::receiver_of(receiver);
    }
#endif
#if defined(NIFT_B4_MUTANT) && NIFT_B4_MUTANT == 4
    (void)in; (void)proto; (void)actual; (void)fault;
    return &spec;  // A4: no redirection (a native meets a foreign receiver)
#else
    if (const natives::BuiltinSpec* sibling = natives::dispatch_sibling(spec, actual)) return sibling;
    dispatch_failed(in, proto, spec, actual, receiver, fault);
    return nullptr;
#endif
}
} // namespace

// CP14: a pure built-in over R[a .. a+c) (receiver first for a method). The
// natives store `out` last, so the result may replace R[a] directly; the
// argument registers are temporaries of this call and are cleared.
bool Vm::builtin(const Instr& in, const Proto* proto, Value* R, Fault& fault) {
    const std::size_t id = static_cast<std::size_t>(in.b - kFirstBuiltin);
    if (id >= natives::builtin_count()) return raise(fault, StopReason::Internal, "unknown built-in");
    const natives::BuiltinSpec* chosen = &natives::builtin_spec(static_cast<natives::BuiltinId>(id));
    std::uint16_t argc = in.c;
    // B4 dispatch precondition (rt/op_admission.h): at a flagged site (Dynamic
    // dispatch, the CP19 session branches) a method native only ever receives a
    // receiver of its own family (redispatch above). Unflagged sites are
    // compile-time proven; their natives keep their own defensive checks.
    if (__builtin_expect(argc & kDynamicDispatch, 0)) {  // flagged sites only (b4-dispatch.md 6: measured)
        argc = static_cast<std::uint16_t>(argc & kCallWindowMask);
        const std::uint32_t accept = natives::receiver_accept(*chosen);
        if (accept != 0 && argc > 0 &&
            (!((accept >> static_cast<unsigned>(R[in.a].kind())) & 1u) ||
             ((accept & natives::kAcceptSubkind) && natives::receiver_of(R[in.a]) != chosen->receiver))) {
            chosen = redispatch(in, proto, *chosen, R[in.a], fault);
            if (!chosen) return false;
        }
    }
    const natives::BuiltinSpec& spec = *chosen;
    natives::Context context;
    context.heap_limit = heap_limit_;
    if (options_.host_env) {
        context.host = *options_.host_env;  // R4: nested injection keeps the caller's Host context
    } else {
        context.host.trace = nift::trace::enabled() ? &nift::rt::host::TraceChannel::process_default() : nullptr;
        context.host.paths = &vm_path_policy();
    }
    context.host.error_code = &context.host_error_code;  // N1: per-call Host code
    context.handles =
        handles::HandleAccess{&handle_table_, handle_context_open_ ? handle_context_ : handles::kDetached};
    context.vm = this; context.emit = &Vm::native_emit; context.publish = &Vm::native_publish;  // output order
    context.in_worker = options_.current_task != nullptr || (coro_ && coro_->current != 0);
    if (spec.id == natives::BuiltinId::ProcessRun || spec.id == natives::BuiltinId::ProcessRunStdout) {
        if (const Note* note = proto->note(static_cast<std::size_t>(&in - proto->code.data())))
            context.process_legacy = note->process_legacy;
    }
    // R2: synchronous process waits participate in R11 task cancellation while
    // a parallel worker drives them (cooperative schedulers keep their own
    // safepoints).
    if (spec.id == natives::BuiltinId::ProcessRun || spec.id == natives::BuiltinId::ProcessRunStdout ||
        spec.id == natives::BuiltinId::ProcessCmdRun) {
        context.task_state = current_task_state();
        context.parallel = options_.parallel.get();
    }
    if (spec.id >= natives::BuiltinId::SharedMutex && spec.id <= natives::BuiltinId::AtomicCompareExchange) {
        context.protos = transfer_map_;
        context.task = options_.current_task; context.parallel = options_.parallel.get();
        // R11: ownership is task-scoped. A cooperative child, main and every
        // parallel worker record have distinct stable identities.
        context.task_state = current_task_state();
        context.owner_token = current_task_identity();
    }
    Value out;
    std::string message;
    natives::Status status;
    // Coro::sleep validates/traces with a zero-duration native call. It does
    // not block; the timer suspension returns the permit separately.
    if (options_.current_task && blocking_host(spec.id) &&
        !(spec.id == natives::BuiltinId::HostSleep && in.c == 1 &&
          R[in.a].is(Kind::Int) && R[in.a].as_int() == 0)) {
        ParallelBlock blocked;
        if (!blocked.admitted()) {
            fault.code = "limit.exceeded"; fault.catchable = false;
            return raise(fault, StopReason::Error, blocked.refusal());
        }
        status = natives::call_builtin(spec, context, &R[in.a], argc, out, message);
    } else status = natives::call_builtin(spec, context, &R[in.a], argc, out, message);
    switch (status) {
        case natives::Status::Ok: break;
        case natives::Status::Error:
            if (spec.id == natives::BuiltinId::StrEncode &&  // rt-lint: allow-string-compare error path
                message == "unknown value or malformed expression: ") {  // rt-lint: allow-string-compare error path
                const auto* note = proto->note(static_cast<std::size_t>(&in - proto->code.data()));
                if (note) message += note->text;
            }
            if (spec.id == natives::BuiltinId::StrEncode && (in.flags & kInstrReturnCall))
                message.insert(0, "return: ");
            if (!context.host_error_code.empty()) fault.code = context.host_error_code;
            return raise(fault, StopReason::Error, std::move(message));
        case natives::Status::Recoverable: {
            // CP15: legacy raises a catchable Error. N1: the HostCall's own
            // code (io.open_failed / io.read_failed / ...) wins over the
            // per-built-in fallback; validate has no HostCall and keeps
            // schema.rejected.
#if defined(NIFT_HOST_MUTANT) && NIFT_HOST_MUTANT == 14
            // N1 negative control: restore the old per-built-in mapping.
            fault.code = std::string(natives::recoverable_code(spec.id));
#else
            fault.code = context.host_error_code.empty()
                             ? std::string(natives::recoverable_code(spec.id))
                             : context.host_error_code;
#endif
            fault.catchable = true;
            raise(fault, StopReason::Error, std::move(message));
            SourceOrigin origin;
            if (!origin_at(proto, report_offset(fault, proto, &in), origin, fault)) {
                fault.catchable = false;
                fault.error = Value();
                return false;
            }
            Value error;
            std::string why;
            if (!make_system_error(fault.code, fault.message, origin, error, why)) {
                fault.catchable = false;
                fault.error = Value();
                return raise(fault, StopReason::Internal, "catchable Error construction: " + why);
            }
            fault.error = std::move(error);
            return false;
        }
        case natives::Status::Limit:
            // CP15 review R2: a fatal, uncatchable resource limit.
            fault.code = "limit.exceeded";
            fault.catchable = false;
            return raise(fault, StopReason::Error, std::move(message));
        case natives::Status::Internal:
            // A receiver or argument kind the compiler promised away.
            return raise(fault, StopReason::Internal,
                         "unexpected operands (compiler defect): built-in " + std::string(spec.name));
        case natives::Status::Memory:
            // The native stopped building its result over the budget (the
            // partial result is already freed): always a stop, never a retry.
            update_heap_limit();
            if (frames_.size() >= kLegacyMaxDepth) {
                beyond_legacy_depth_ = true;
                return raise(fault, StopReason::Error, "callable recursion depth exceeded (memory budget)");
            }
            return raise(fault, StopReason::Internal, "memory budget exceeded");
    }
    R[in.a] = std::move(out);
    for (std::uint16_t k = 1; k < argc; ++k) R[in.a + k] = Value();
    return true;
}


} // namespace nift::rt
