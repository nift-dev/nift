#include "rt/read_value_inject.h"
// rt-lint: cold-file R4 live non-JSON injection compile and execution

#include "rt/read_value_inject_support.h"

#include "ReadLimit.h"
#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/build.h"
#include "rt/cell.h"
#include "rt/compiler.h"
#include "rt/compiler_eval.h"
#include "rt/compiler_inject.h"
#include "rt/infer.h"
#include "rt/parser.h"
#include "rt/proto.h"
#include "rt/unit_check.h"
#include "rt/vm.h"

#include <algorithm>
#include <string>

namespace nift::rt::natives {
namespace {
constexpr std::string_view kResultKey = "\x1fnift:inject:result";
constexpr std::string_view kCommitKey = "\x1fnift:inject:commit";
thread_local int evaluating_live = 0;

struct ProtectedScope {
    const std::vector<std::string>* saved = nift::rt::detail::inject_protected_names();
    ProtectedScope(bool active, const std::vector<std::string>& names) {
        if (active) nift::rt::detail::set_inject_protected_names(&names);
    }
    ~ProtectedScope() { nift::rt::detail::set_inject_protected_names(saved); }
};

struct LiveUnit {
    SessionCompileContext ns;
    std::shared_ptr<Program> owned;
    std::vector<const Proto*> linked;
    std::vector<Value> globals;
    std::vector<std::uint8_t> ready;
    std::vector<const void*> unsafe_callable_codes;
    std::vector<const void*> caller_owned;
    std::vector<Value> caller_roots;
    std::size_t base = 1;
};

Status build_live_unit(const Context& context, const LiveEnvironment& env, const std::string& wrapper,
                       LiveUnit& unit, std::string& error) {
    const auto fail = [&](std::string message) {
        error = message.rfind("inject: ", 0) == 0 ? std::move(message) : "inject: " + std::move(message);
        return Status::Error;
    };
    unit.ns.live_environment = true;
    std::size_t env_slots = env.globals.size();
    unit.globals = env.globals;
    unit.ready = env.ready;
    std::vector<const Proto*> caller_protos;
    if (context.caller_protos) caller_protos = *context.caller_protos;
    unit.base = std::max<std::size_t>(1, caller_protos.size());
    const KindSet permissive = kKindAll | kKindDynamic;
    for (const RawLiveBinding& binding : env.bindings) {
        if (!binding.live) continue;
        SessionSymbol symbol;
        symbol.name = binding.name;
        symbol.defined = true;
        symbol.kinds = symbol.contract = binding.kinds ? binding.kinds : permissive;
        symbol.readonly = binding.readonly;
        symbol.const_array = binding.const_array;
        symbol.const_scalar = binding.const_scalar;
        Value current;
        if (binding.global) {
            symbol.slot = binding.slot;
            symbol.type_slot = binding.type_slot;
            symbol.plain_global = true;
            if (const Value* value = context.caller_globals && binding.slot < context.caller_globals->size()
                                           ? &(*context.caller_globals)[binding.slot] : nullptr)
                current = *value;
        } else {
            current = cell_load(binding.value);
            symbol.slot = static_cast<std::uint16_t>(env_slots);
            symbol.type_slot = static_cast<std::uint16_t>(env_slots + 1);
            env_slots += 2;
            unit.globals.resize(env_slots);
            unit.globals[symbol.slot] = binding.value;
            std::int64_t type = -1;
            if (const CellObject* cell = cell_of(binding.value)) type = cell->binding_type;
            unit.globals[symbol.type_slot] = Value::integer(type);
        }
        if (current.is(Kind::Function)) {
            symbol.callable = true;
            symbol.injected_callable = true;
            const auto* function = current.heap_as<FunctionObject>();
            if (function && function->code) {
                const auto* code = static_cast<const Proto*>(function->code);
                symbol.arity = code->nparams;
                symbol.returns = code->session_returns ? code->session_returns : permissive;
                symbol.params.assign(code->nparams, permissive);
                symbol.param_types.assign(code->nparams, 0xffff);
            }
        }
        unit.ns.symbols.push_back(std::move(symbol));
    }
    unit.ns.slots = static_cast<std::uint16_t>(env_slots);
    unit.globals.resize(env_slots);
    if (unit.ready.size() < env_slots) unit.ready.resize(env_slots, 0);

    Ast ast(wrapper);
    ParseResult parsed = parse_script(ast);
    if (!parsed.ok) return fail(parsed.error.message);
    if (first_opaque_node(ast, parsed.root) != kNoNode) return fail("source the VM parser does not structure");
    CompileLimits limits;
    limits.session = &unit.ns;
    ProtectedScope protect(true, env.protected_names);
    CompileResult compiled = compile_eval_program(ast, parsed.root, limits);
    if (!compiled.program) return fail(compiled.reason.empty() ? "cannot evaluate injected expression"
                                                               : compiled.reason);
    unit.owned = std::shared_ptr<Program>(std::move(compiled.program));
    if (unit.ns.slots > unit.globals.size()) {
        unit.globals.resize(unit.ns.slots);
        if (unit.ready.size() < unit.globals.size()) unit.ready.resize(unit.globals.size(), 0);
    }
    Program& program = *unit.owned;
    if (context.child_callable_codes) unit.unsafe_callable_codes = *context.child_callable_codes;
    for (const auto& proto : program.protos)
        if (proto) unit.unsafe_callable_codes.push_back(proto.get());
    const std::size_t injected = program.protos.size();
    unit.linked.assign(std::max(unit.base, unit.base + injected - 1), nullptr);
    for (std::size_t k = 0; k < caller_protos.size() && k < unit.linked.size(); ++k)
        unit.linked[k] = caller_protos[k];
    for (std::size_t k = 1; k < injected; ++k) unit.linked[unit.base + k - 1] = program.protos[k].get();
    for (auto& proto : program.protos) {
        if (!proto) continue;
        for (Instr& instruction : proto->code) {
            if (instruction.op != OpCode::Call && instruction.op != OpCode::Spawn &&
                instruction.op != OpCode::LoadFunction && instruction.op != OpCode::Closure) continue;
            if (instruction.b == 0 || instruction.b >= injected) continue;
            instruction.b = static_cast<std::uint16_t>(unit.base + instruction.b - 1);
        }
    }
    return Status::Ok;
}

Status execute_live_unit(const Context& context, const LiveEnvironment& env, std::size_t budget, LiveUnit& unit,
                         const std::string& label, Value& out, std::string& error) {
    const auto fail = [&](std::string message) {
        error = message.rfind("inject: ", 0) == 0 ? std::move(message) : "inject: " + std::move(message);
        return Status::Error;
    };
    const auto limit_error = [&](std::string why) {
        const auto setting = nift::readlimit::current();
        error = nift::readlimit::exceeded_message(label, why, setting.bytes);
        if (context.host.error_code) *context.host.error_code = "limit.exceeded";
        return Status::Limit;
    };
    unit.caller_owned.clear();
    unit.caller_roots = unit.globals;
    for (const Value& value : unit.globals) collect_live_owned_containers(value, unit.caller_owned);
    std::sort(unit.caller_owned.begin(), unit.caller_owned.end());
    unit.caller_owned.erase(std::unique(unit.caller_owned.begin(), unit.caller_owned.end()),
                            unit.caller_owned.end());
    VmOptions options;
    options.heap_budget = budget;
    options.host_env = &context.host;
    Value returned;
    options.return_value = &returned;
    options.session_globals = &unit.globals;
    options.global_ready_seed = &unit.ready;
    options.unsafe_callable_codes = &unit.unsafe_callable_codes;
    options.caller_owned_containers = &unit.caller_owned;
    options.injection_roots = context.injection_roots ? context.injection_roots : &unit.caller_roots;
    options.current_task = context.task;  // inherit caller task identity/cancellation checks
    Vm vm(*unit.owned, options);
    std::string output;
    const VmResult result = vm.run_session_unit(*unit.owned, unit.linked, output);
    if (!output.empty() && context.emit) context.emit(context.vm, output);
    if (result.reason == StopReason::Internal) {
        if (result.message == "memory budget exceeded") return limit_error("the value produced by a token");
        error = label + ": " + result.message;
        return Status::Internal;
    }
    if (result.reason != StopReason::None) {
        error = result.message.rfind(label + ": ", 0) == 0 ? result.message : label + ": " + result.message;
        return Status::Error;
    }
    // Safety net: all start-of-run caller roots (const/non-commit and captured
    // state included) are rescanned after the child run. If an escape somehow
    // remains, retain the child Program on every escaped callable and fail.
    bool escaped = false;
    const std::vector<Value>& roots = context.injection_roots ? *context.injection_roots : unit.caller_roots;
    for (const Value& root : roots)
        if (retain_escaped_callables(root, &unit.unsafe_callable_codes, unit.owned)) escaped = true;
    if (escaped) return fail("injected callable cannot escape the live injection");
    if (!live_value_serializable(returned)) {
        if (returned.is(Kind::Bytes)) return fail("bytes values are not serializable");
        return fail("opaque runtime value is not serializable");
    }
    if (contains_unsafe_callable(returned, &unit.unsafe_callable_codes))
        return fail("callable values are not serializable");
    build::Object commit;
    for (const RawLiveBinding& binding : env.bindings) {
        if (!binding.commit) continue;
        Value value;
        if (!binding.live) {
            value = binding.initial;
        } else if (binding.global) {
            if (binding.slot < unit.globals.size()) value = unit.globals[binding.slot];
        } else {
            for (const auto& symbol : unit.ns.symbols)
                if (symbol.name == binding.name && symbol.slot < unit.globals.size() &&
                    unit.globals[symbol.slot].is(Kind::Cell)) {
                    value = cell_load(unit.globals[symbol.slot]);
                    break;
                }
        }
        if (contains_unsafe_callable(value, &unit.unsafe_callable_codes))
            return fail("callable values are not serializable");
        commit.set(atom(binding.name), std::move(value));
    }
    build::Object wrapper_value;
    wrapper_value.set(atom(std::string(kResultKey)), std::move(returned));
    wrapper_value.set(atom(std::string(kCommitKey)), std::move(commit).publish());
    out = std::move(wrapper_value).publish();
    return Status::Ok;
}
} // namespace

bool live_inject_environment(const Value& environment) {
    if (!environment.is(Kind::Object)) return false;
    return object_get(environment, atom(std::string("\x1fnift:inject:live"))) != nullptr;
}

Status eval_live_inject(const Context& context, std::string_view token, const Value& environment, Value& out,
                        std::string& error) {
    const std::string label = "inject";
    const auto fail = [&](std::string message) {
        error = message.rfind(label + ": ", 0) == 0 ? std::move(message) : label + ": " + std::move(message);
        return Status::Error;
    };
    if (evaluating_live >= 8) return fail("evaluation nesting is too deep");
    struct Guard {
        Guard() { ++evaluating_live; }
        ~Guard() { --evaluating_live; }
    } guard;
    const nift::readlimit::Setting setting = nift::readlimit::current();
    if (!setting.valid) {
        error = nift::readlimit::invalid_message(label, setting);
        if (context.host.error_code) *context.host.error_code = "runtime.invalid_argument";
        return Status::Error;
    }
    const std::size_t live = live_heap_bytes();
    const std::size_t extra = static_cast<std::size_t>(setting.bytes);
    std::size_t budget = live <= static_cast<std::size_t>(-1) - extra ? live + extra : static_cast<std::size_t>(-1);
    if (context.heap_limit != Context::kNoHeapLimit && context.heap_limit < budget) budget = context.heap_limit;
    const std::size_t available_heap = context.heap_limit == Context::kNoHeapLimit
                                           ? static_cast<std::size_t>(setting.bytes)
                                           : (context.heap_limit > live ? context.heap_limit - live : 0);
    const std::size_t snapshot_budget =
        std::min({static_cast<std::size_t>(setting.bytes), available_heap, std::size_t(64) << 10});
    if (token.size() > snapshot_budget) {
        error = label + ": source is too large for the evaluation snapshot (" + std::to_string(token.size()) +
                " bytes, limit " + std::to_string(snapshot_budget) + " bytes)";
        if (context.host.error_code) *context.host.error_code = "limit.exceeded";
        return Status::Limit;
    }
    LiveEnvironment env;
    if (collect_live_environment(context, token, environment, env, error) != Status::Ok) return Status::Error;
    LiveUnit unit;
    if (build_live_unit(context, env, env.wrapper, unit, error) != Status::Ok) {
        std::string reason = error;
        const std::string prefix = label + ": ";
        if (reason.rfind(prefix, 0) == 0) reason.erase(0, prefix.size());
        error = label + ": cannot evaluate injected expression '" + std::string(token) + "': " + reason;
        return Status::Error;
    }
    return execute_live_unit(context, env, budget, unit, label, out, error);
}

} // namespace nift::rt::natives
