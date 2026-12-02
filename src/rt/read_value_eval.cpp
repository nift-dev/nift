#include "rt/read_value_eval.h"
#include "rt/read_value_env.h"
// rt-lint: cold-file read_val token evaluation (compile + nested VM run)

#include "ReadLimit.h"
#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/collection.h"
#include "rt/compiler.h"
#include "rt/compiler_eval.h"
#include "rt/heap_account.h"
#include "rt/literal.h"
#include "rt/module_host_order.h"
#include "rt/native.h"
#include "rt/natives/format_methods.h"
#include "rt/parser.h"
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

bool environment_serializable(const Value& value, int depth) {
    if (depth > 128) return false;
    switch (value.kind()) {
        case Kind::Null: case Kind::Bool: case Kind::Int: case Kind::Double: case Kind::Decimal:
        case Kind::String:
            return true;
        case Kind::Array: {
            for (const Value& item : array_items(value))
                if (!environment_serializable(item, depth + 1)) return false;
            return true;
        }
        case Kind::Object: {
            for (const auto& entry : object_entries(value))
                if (!environment_serializable(entry.second, depth + 1)) return false;
            return true;
        }
        default: return false;
    }
}

bool valid_binding_name(std::string_view name) {
    if (name.empty()) return false;
    const auto first = static_cast<unsigned char>(name.front());
    if (!(std::isalpha(first) || first == '_')) return false;
    for (const unsigned char c : name)
        if (!(std::isalnum(c) || c == '_')) return false;
    return true;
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

bool program_has_host_effect(const Program& program) {
    for (const auto& proto : program.protos) {
        if (!proto) continue;
        for (const Instr& in : proto->code) {
            if (in.op != OpCode::CallNative || in.b < kFirstBuiltin) continue;
            const auto id = static_cast<BuiltinId>(in.b - kFirstBuiltin);
            if (id >= BuiltinId::Count) continue;
            if (builtin_effect(id) != BuiltinEffect::Pure) return true;
        }
    }
    return false;
}

struct OmittedBinding {
    std::string name;
    std::string why;
};

bool build_environment_source(const Value& environment, std::string_view token, EnvironmentText& env,
                              std::size_t budget, std::string& source, std::vector<OmittedBinding>& omitted,
                              std::string& error) {
    std::size_t remaining = budget;
    for (const auto& entry : object_entries(environment)) {
        const std::string_view name = atom_text(entry.first);
        if (!valid_binding_name(name)) continue;
        if (!environment_serializable(entry.second, 0)) {
            omitted.push_back({std::string(name), "not representable as a literal value"});
            continue;
        }
        EnvironmentText piece;
        piece.prefix = env.prefix;
        piece.token_text = env.token_text;
        piece.next = env.next;
        piece.limit = remaining;
        std::string binding = std::string(name) + " := ";
        const std::size_t prefix_bytes = binding.size();
        if (!append_environment_literal(entry.second, 0, binding, piece, error) ||
            binding.size() - prefix_bytes > remaining) {
            omitted.push_back({std::string(name),
                               error == "read_val: snapshot budget exceeded" ? "too large for the snapshot budget"
                                                                            : "not representable as a literal value"});
            error.clear();
            continue;
        }
        remaining -= binding.size() - prefix_bytes;
        env.next = piece.next;
        env.strings.insert(piece.strings.begin(), piece.strings.end());
        env.keys.insert(piece.keys.begin(), piece.keys.end());
        source.append(binding);
        source.push_back('\n');
    }
    source.append("return (\n");
    source.append(token);
    source.append("\n)\n");
    return true;
}

} // namespace

Status eval_read_token(const Context& context, std::string_view token, const Value* environment, Value& out,
                       std::string& error) {
    if (evaluating_token >= 8) {
        error = "read_val: evaluation nesting is too deep";
        return Status::Error;
    }
    struct Guard {
        Guard() { ++evaluating_token; }
        ~Guard() { --evaluating_token; }
    } guard;

    if (token_has_mutation(token)) {
        error = "read_val: mutation in a value token is not supported";
        return Status::Error;
    }

    const nift::readlimit::Setting setting = nift::readlimit::current();
    if (!setting.valid) {
        error = nift::readlimit::invalid_message("read_val", setting);
        if (context.host.error_code) *context.host.error_code = "runtime.invalid_argument";
        return Status::Error;
    }
    const std::size_t live = live_heap_bytes();
    const std::size_t extra = static_cast<std::size_t>(setting.bytes);
    std::size_t budget = live <= static_cast<std::size_t>(-1) - extra ? live + extra : static_cast<std::size_t>(-1);
    if (context.heap_limit != Context::kNoHeapLimit && context.heap_limit < budget) budget = context.heap_limit;
    const auto limit_error = [&](std::string why) {
        error = nift::readlimit::exceeded_message("read_val", why, setting.bytes);
        if (context.host.error_code) *context.host.error_code = "limit.exceeded";
        return Status::Limit;
    };
    const std::size_t available_heap = context.heap_limit == Context::kNoHeapLimit
                                           ? static_cast<std::size_t>(setting.bytes)
                                           : (context.heap_limit > live ? context.heap_limit - live : 0);
    const std::size_t snapshot_budget =
        std::min({static_cast<std::size_t>(setting.bytes), available_heap, kSnapshotSourceCap});

    const auto evaluate = [&](const std::string& source, bool script, const EnvironmentText* env, Value& value,
                              std::string& why, bool& internal) -> bool {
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
        if (program_has_host_effect(*compiled.program)) {
            why = "evaluating this expression would run a host operation";
            return false;
        }
        if (program_has_mutation(*compiled.program)) {
            why = "evaluating this expression would mutate a binding";
            return false;
        }
        VmOptions options;
        options.heap_budget = budget;
        Value returned;
        options.return_value = &returned;
        Vm vm(*compiled.program, options);
        std::string output;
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

    // Prefer the caller-scope form when the compiler supplied an environment.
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
        {
            Value value;
            bool internal = false;
            if (evaluate(source, true, &env, value, why, internal)) {
                if (contains_forbidden_value(value, 0)) {
                    if (value.is(Kind::Bytes))
                        error = "read_val: bytes values are not serializable";
                    else
                        error = "read_val: opaque runtime value is not serializable";
                    return Status::Error;
                }
                out = std::move(value);
                return Status::Ok;
            }
            if (internal && why == "memory budget exceeded") return limit_error("the value produced by a token");
            if (internal) { error = "read_val: " + why; return Status::Internal; }
            for (const auto& binding : omitted) {
                if (token_mentions_identifier(token, binding.name)) {
                    error = "read_val: binding '" + binding.name + "' was omitted from the caller snapshot: " +
                            binding.why;
                    return Status::Error;
                }
            }
            if (why == "evaluating this expression would run a host operation" ||
                why == "evaluating this expression would mutate a binding" ||
                why == "expression produced output") {
                error = "read_val: " + why;
                return Status::Error;
            }
            // A token that needs no caller binding still evaluates in the plain
            // form; a token that does need one fails there with the compiler's
            // precise free-name reason.
        }
    }

    Value value;
    std::string why;
    bool internal = false;
    if (!evaluate(std::string(token), false, nullptr, value, why, internal)) {
        if (internal && why == "memory budget exceeded") return limit_error("the value produced by a token");
        if (internal) { error = "read_val: " + why; return Status::Internal; }
        if (why == "evaluating this expression would run a host operation" ||
            why == "evaluating this expression would mutate a binding" ||
            why == "expression produced output")
            error = "read_val: " + why;
        else
            error = "read_val: cannot evaluate value '" + std::string(token) + "': " + why;
        return Status::Error;
    }
    if (contains_forbidden_value(value, 0)) {
        if (value.is(Kind::Bytes))
            error = "read_val: bytes values are not serializable";
        else
            error = "read_val: opaque runtime value is not serializable";
        return Status::Error;
    }
    out = std::move(value);
    return Status::Ok;
}

} // namespace nift::rt::natives
