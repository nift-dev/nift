#include "rt/read_value_eval.h"
#include "rt/read_value_env.h"
#include "rt/read_value_inject.h"
// rt-lint: cold-file read_val token evaluation (compile + nested VM run)

#include "ReadLimit.h"
#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/build.h"
#include "rt/cell.h"
#include "rt/collection.h"
#include "rt/compiler.h"
#include "rt/compiler_eval.h"
#include "rt/infer.h"
#include "rt/compiler_inject.h"
#include "rt/heap_account.h"
#include "rt/literal.h"
#include "rt/module_host_order.h"
#include "rt/native.h"
#include "rt/natives/format_methods.h"
#include "rt/parser.h"
#include "rt/string.h"
#include "rt/structs.h"
#include "rt/unit_check.h"
#include "rt/vm.h"

#include <atomic>
#include <random>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nift::rt::natives {

namespace {

// Dynamic evaluation of one read_val token on the Runtime 2.0 VM. The token is
// bounded by NIFT_READ_LIMIT before it arrives here; this second bound keeps
// nested evaluation from recursing without limit and refuses any expression
// that would run a host or shared operation (read_val is a value reader, not a
// second entry point for I/O).
thread_local int evaluating_token = 0;

// Snapshot source budget: min(NIFT_READ_LIMIT, available heap, 64 KiB). The
// fixed cap bounds both the source string and the compiler's AST/register
// expansion even under a default 1 GiB read limit (a huge array literal is
// omitted instead of exhausting the compiler); the read limit makes a small
// limit keep the whole snapshot correspondingly small. Each binding is
// serialized against the remaining budget and omitted (with a diagnostic)
// when it does not fit; unrelated safe bindings still fit.
constexpr std::size_t kSnapshotSourceCap = std::size_t(64) << 10;

bool contains_forbidden_value(const Value& value, int depth) {
    if (depth > 128) return true;
    switch (value.kind()) {
        case Kind::Bytes: case Kind::Function: case Kind::Handle: case Kind::Future: case Kind::Cell:
            return true;
        case Kind::Array: {
            for (const Value& item : array_items(value))
                if (contains_forbidden_value(item, depth + 1)) return true;
            return false;
        }
        case Kind::Object: {
            for (const auto& entry : object_entries(value))
                if (contains_forbidden_value(entry.second, depth + 1)) return true;
            return false;
        }
        case Kind::Collection: {
            for (const Value& item : collection_items(value))
                if (contains_forbidden_value(item, depth + 1)) return true;
            return false;
        }
        case Kind::Struct: {
            for (const auto& field : value.heap_as<StructObject>()->fields)
                if (contains_forbidden_value(field.second, depth + 1)) return true;
            return false;
        }
        case Kind::Error: {
            const ErrorObject* error = value.heap_as<ErrorObject>();
            return error && error->cause.is(Kind::Error) && contains_forbidden_value(error->cause, depth + 1);
        }
        default: return false;
    }
}

const std::unordered_set<std::string_view>& mutating_methods() {
    static const std::unordered_set<std::string_view> names = {
        "append", "clear", "erase", "fill", "insert", "insert_after", "insert_before", "merge",
        "merge_deep", "pop", "prepend", "push", "remove", "reverse", "set", "shift", "splice",
        "sort", "sort_by", "unshift"};
    return names;
}

// A token that assigns, increments, declares or calls a mutating method would
// change the caller's bindings in legacy. The environment is a snapshot, so we
// refuse these before evaluation rather than silently returning a value with
// the mutation lost.
bool token_has_mutation(std::string_view token) {
    Ast ast(token);
    const ParseResult parsed = [&] {
        ParseResult result;
        result.root = parse_eval_expression(ast, 0, static_cast<std::uint32_t>(token.size()));
        return result;
    }();
    if (!parsed.ok || parsed.root == kNoNode) return false;
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& node = ast.at(id);
        if (node.kind == NodeKind::Assign || node.kind == NodeKind::CompoundAssign ||
            node.kind == NodeKind::IncDec || node.kind == NodeKind::Declare || node.kind == NodeKind::Pattern)
            return true;
        if (node.kind == NodeKind::Call && ast.at(node.a).kind == NodeKind::Member) {
            const Node& member = ast.at(node.a);
            if (member.b != kNoNode && mutating_methods().count(ast.text(ast.at(member.b))) != 0)
                return true;
        }
    }
    return false;
}

bool token_mentions_identifier(std::string_view token, std::string_view name) {
    Ast ast(token);
    ParseResult parsed;
    parsed.root = parse_eval_expression(ast, 0, static_cast<std::uint32_t>(token.size()));
    if (!parsed.ok || parsed.root == kNoNode) return token.find(name) != std::string_view::npos;
    std::unordered_set<NodeId> property_names;
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& node = ast.at(id);
        if ((node.kind == NodeKind::Member || node.kind == NodeKind::SafeMember) && node.b != kNoNode)
            property_names.insert(node.b);
        if (node.kind == NodeKind::Property && node.a != kNoNode) property_names.insert(node.a);
    }
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& node = ast.at(id);
        if (node.kind == NodeKind::Ident && !property_names.count(id) && ast.text(node) == name) return true;
    }
    return false;
}

struct ProtectedScope {
    const std::vector<std::string>* saved = nift::rt::detail::inject_protected_names();
    ProtectedScope(bool active, const std::vector<std::string>& names) {
        if (active) nift::rt::detail::set_inject_protected_names(&names);
    }
    ~ProtectedScope() { nift::rt::detail::set_inject_protected_names(saved); }
};

bool program_has_mutation(const Program& program) {
    for (const auto& proto : program.protos) {
        if (!proto) continue;
        for (const Instr& in : proto->code) {
            switch (in.op) {
                case OpCode::SetGlobal: case OpCode::SetUpvalue: case OpCode::CellStore:
                case OpCode::CellStoreCached: case OpCode::SetIndex: case OpCode::Push:
                case OpCode::FieldSet: case OpCode::ArrayMutate: case OpCode::KeyedMutate:
                    return true;
                default: break;
            }
        }
    }
    return false;
}

bool program_has_disallowed_host_effect(const Program& program, bool allow_inject) {
    for (const auto& proto : program.protos) {
        if (!proto) continue;
        for (const Instr& in : proto->code) {
            if (in.op != OpCode::CallNative || in.b < kFirstBuiltin) continue;
            const auto id = static_cast<BuiltinId>(in.b - kFirstBuiltin);
            if (id >= BuiltinId::Count) continue;
            if (builtin_effect(id) == BuiltinEffect::Pure) continue;
            // Nested inject is the one host operation an injected expression may perform.
            if (allow_inject && (id == BuiltinId::Inject || id == BuiltinId::InjectPrepare ||
                                 id == BuiltinId::InjectEval)) continue;
            return true;
        }
    }
    return false;
}

} // namespace

Status eval_dynamic(const Context& context, std::string_view token, const Value* environment, bool inject,
                    Value& out, std::string& error) {
    const std::string label = inject ? "inject" : "read_val";
    const auto fail_dynamic = [&](std::string message) {
        error = message.rfind(label + ": ", 0) == 0 ? std::move(message) : label + ": " + std::move(message);
        return Status::Error;
    };
    if (evaluating_token >= 8) return fail_dynamic("evaluation nesting is too deep");
    struct Guard {
        Guard() { ++evaluating_token; }
        ~Guard() { --evaluating_token; }
    } guard;
    if (token_has_mutation(token))
        return fail_dynamic(inject ? "declaration or mutation in an injected expression is not supported"
                                   : "mutation in a value token is not supported");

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
    const auto limit_error = [&](std::string why) {
        error = nift::readlimit::exceeded_message(label, why, setting.bytes);
        if (context.host.error_code) *context.host.error_code = "limit.exceeded";
        return Status::Limit;
    };
    const std::size_t available_heap = context.heap_limit == Context::kNoHeapLimit
                                           ? static_cast<std::size_t>(setting.bytes)
                                           : (context.heap_limit > live ? context.heap_limit - live : 0);
    const std::size_t snapshot_budget =
        std::min({static_cast<std::size_t>(setting.bytes), available_heap, kSnapshotSourceCap});
    if (inject && token.size() > snapshot_budget) {
        error = label + ": source is too large for the evaluation snapshot (" + std::to_string(token.size()) +
                " bytes, limit " + std::to_string(snapshot_budget) + " bytes)";
        if (context.host.error_code) *context.host.error_code = "limit.exceeded";
        return Status::Limit;
    }

    const auto evaluate = [&](const std::string& source, bool script, const EnvironmentText* env, Value& value,
                              std::string& why, bool& internal, bool& ran) -> bool {
        ran = false;
        Ast ast(source);
        ParseResult parsed;
        if (script) parsed = parse_script(ast);
        else parsed.root = parse_eval_expression(ast, 0, static_cast<std::uint32_t>(source.size()));
        if (!parsed.ok) { why = parsed.error.message; return false; }
        normalize_eval_callbacks(ast, parsed.root);
        if (first_opaque_node(ast, parsed.root) != kNoNode) {
            why = "source the VM parser does not structure";
            return false;
        }
        CompileResult compiled = script ? compile_eval_program(ast, parsed.root)
                                        : compile_eval_program(ast, make_eval_program(ast, parsed.root));
        if (!compiled.program) { why = compiled.reason; return false; }
        if (env) substitute_constants(*compiled.program, *env);
        if (program_has_disallowed_host_effect(*compiled.program, inject)) {
            why = "evaluating this expression would run a host operation";
            return false;
        }
        if (program_has_mutation(*compiled.program)) {
            why = "evaluating this expression would mutate a binding";
            return false;
        }
        VmOptions options;
        options.heap_budget = budget;
        options.host_env = &context.host;  // nested injection keeps trace/path policy/observation
        Value returned;
        options.return_value = &returned;
        Vm vm(*compiled.program, options);
        std::string output;
        ran = true;
        const VmResult result = vm.run(output);
        if (result.reason == StopReason::Internal) {
            why = result.message;
            internal = true;
            return false;
        }
        if (result.reason != StopReason::None) { why = result.message; return false; }
        if (!output.empty()) { why = "expression produced output"; return false; }
        value = std::move(returned);
        return true;
    };

    if (environment && environment->is(Kind::Object)) {
        EnvironmentText env;
        static std::atomic<std::uint64_t> nonce{0};
        std::random_device random;
        env.prefix = "__nift_read_env_" + std::to_string(random()) + "_" + std::to_string(random()) + "_" +
                     std::to_string(nonce.fetch_add(1, std::memory_order_relaxed)) + "_";
        env.token_text.assign(token);
        std::string source;
        std::string why;
        std::vector<OmittedBinding> omitted;
        build_environment_source(*environment, token, env, snapshot_budget, source, omitted, why);
        for (const auto& binding : omitted) {
            if (token_mentions_identifier(token, binding.name))
                return fail_dynamic("binding '" + binding.name + "' was omitted from the caller snapshot: " +
                                    binding.why);
        }
        std::vector<std::string> inherited_protected;
        if (inject) collect_environment_protected_names(*environment, inherited_protected);
        ProtectedScope restore_protected(inject, inherited_protected);
        {
            Value value;
            bool internal = false;
            bool ran = false;
            if (evaluate(source, true, &env, value, why, internal, ran)) {
                if (contains_forbidden_value(value, 0)) {
                    if (value.is(Kind::Bytes))
                        return fail_dynamic("bytes values are not serializable");
                    return fail_dynamic("opaque runtime value is not serializable");
                }
                out = std::move(value);
                return Status::Ok;
            }
            if (internal && why == "memory budget exceeded") return limit_error("the value produced by a token");
            if (internal) { error = label + ": " + why; return Status::Internal; }
            if (ran) return fail_dynamic(why);
            if (why == "evaluating this expression would run a host operation" ||
                why == "evaluating this expression would mutate a binding" ||
                why == "expression produced output")
                return fail_dynamic(why);
        }
    }

    Value value;
    std::string why;
    bool internal = false;
    bool ran = false;
    if (!evaluate(std::string(token), false, nullptr, value, why, internal, ran)) {
        if (internal && why == "memory budget exceeded") return limit_error("the value produced by a token");
        if (internal) { error = label + ": " + why; return Status::Internal; }
        if (why == "evaluating this expression would run a host operation" ||
            why == "evaluating this expression would mutate a binding" ||
            why == "expression produced output")
            return fail_dynamic(why);
        return fail_dynamic("cannot evaluate " + std::string(inject ? "injected expression" : "value") + " '" +
                            std::string(token) + "': " + why);
    }
    if (contains_forbidden_value(value, 0)) {
        if (value.is(Kind::Bytes)) return fail_dynamic("bytes values are not serializable");
        return fail_dynamic("opaque runtime value is not serializable");
    }
    out = std::move(value);
    return Status::Ok;
}

Status eval_read_token(const Context& context, std::string_view token, const Value* environment, Value& out,
                       std::string& error) {
    return eval_dynamic(context, token, environment, false, out, error);
}

Status eval_inject_source(const Context& context, std::string_view source, const Value* environment, Value& out,
                          std::string& error) {
    if (environment && live_inject_environment(*environment))
        return eval_live_inject(context, source, *environment, out, error);
    return eval_dynamic(context, source, environment, true, out, error);
}
} // namespace nift::rt::natives
