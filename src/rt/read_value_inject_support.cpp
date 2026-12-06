#include "rt/read_value_inject_support.h"
// rt-lint: cold-file R4 live caller environment collection

#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/cell.h"
#include "rt/parser.h"
#include "rt/string.h"
#include "rt/unit_check.h"

#include <algorithm>
#include <atomic>
#include <unordered_set>

namespace nift::rt::natives {
namespace {
constexpr std::string_view kLiveBindingsKey = "\x1fnift:inject:live";
constexpr std::string_view kOmittedNamesKey = "\x1fnift:inject:omitted";

const Value* field(const Value& object, std::string_view name) {
    return object.is(Kind::Object) ? object_get(object, atom(std::string(name))) : nullptr;
}

bool live_value_allowed(const Value& value, int depth) {
    if (depth > 128) return false;
    switch (value.kind()) {
        case Kind::Null: case Kind::Bool: case Kind::Int: case Kind::Double: case Kind::Decimal:
        case Kind::String: case Kind::Function:
            return true;
        case Kind::Array: {
            for (const Value& item : array_items(value))
                if (!live_value_allowed(item, depth + 1)) return false;
            return true;
        }
        case Kind::Object: {
            for (const auto& entry : object_entries(value))
                if (!live_value_allowed(entry.second, depth + 1)) return false;
            return true;
        }
        default: return false;
    }
}

const Value* caller_global(const Context& context, std::uint16_t slot) {
    if (context.caller_globals == nullptr || slot >= context.caller_globals->size()) return nullptr;
    return &(*context.caller_globals)[slot];
}

bool token_mentions_identifier(std::string_view token, std::string_view name) {
    Ast ast(token);
    const ParseResult parsed = parse_script(ast);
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

std::string live_wrapper_source(std::string_view token, const Ast& ast, NodeId root, std::string_view name) {
    const Node& node = ast.at(root);
    std::string source = "fn(";
    source.append(name);
    source.append("()) {\n");
    if (node.kind == NodeKind::Declare && node.a != kNoNode) {
        source.append(token);
        source.append("\nreturn (");
        source.append(ast.text(ast.at(node.a)));
        source.append(")");
    } else {
        source.append("return (\n");
        source.append(token);
        source.append("\n)");
    }
    source.append("\n}\nreturn ");
    source.append(name);
    source.append("()\n");
    return source;
}

std::string live_script_wrapper_source(std::string_view token, const Ast& ast, NodeId root, std::string_view name) {
    const Node& program = ast.at(root);
    NodeId last = kNoNode;
    for (std::uint32_t k = 0; k < program.count; ++k) {
        const NodeId item = ast.list(program)[k];
        if (ast.at(item).kind != NodeKind::Comment) last = item;
    }
    std::string body;
    bool returns = false;
    if (last != kNoNode) {
        const Node& node = ast.at(last);
        if (node.kind == NodeKind::Return) {
            body.assign(token);
            returns = true;
        } else if (node.kind == NodeKind::Declare && node.a != kNoNode &&
                   ast.at(node.a).kind == NodeKind::Ident) {
            body.assign(token);
            body.append("\nreturn (");
            body.append(ast.text(ast.at(node.a)));
            body.append(")");
            returns = true;
        } else if (node.kind == NodeKind::ExprStmt && node.a != kNoNode) {
            body.assign(ast.source().substr(0, node.begin));
            body.append("return (");
            body.append(ast.source().substr(ast.at(node.a).begin, ast.at(node.a).end - ast.at(node.a).begin));
            body.append(")");
            returns = true;
        } else {
            const std::string_view tail = ast.source().substr(node.begin, node.end - node.begin);
            Ast expression(tail);
            ParseResult parsed;
            parsed.root = parse_eval_expression(expression, 0, static_cast<std::uint32_t>(tail.size()));
            if (parsed.ok && parsed.root != kNoNode && first_opaque_node(expression, parsed.root) == kNoNode) {
                body.assign(ast.source().substr(0, node.begin));
                body.append("return (");
                body.append(tail);
                body.append(")");
                returns = true;
            }
        }
    }
    if (!returns) body.assign(token);
    std::string source = "fn(";
    source.append(name);
    source.append("()) {\n");
    source.append(body);
    if (!returns) source.append("\nreturn null");
    source.append("\n}\nreturn ");
    source.append(name);
    source.append("()\n");
    return source;
}

std::string make_wrapper(std::string_view token) {
    static std::atomic<std::uint64_t> nonce{0};
    const std::string function_name = "__nift_inject_live_" +
        std::to_string(nonce.fetch_add(1, std::memory_order_relaxed)) + "__";
    Ast probe(token);
    ParseResult parsed_probe;
    parsed_probe.root = parse_eval_expression(probe, 0, static_cast<std::uint32_t>(token.size()));
    const bool expression = parsed_probe.ok && parsed_probe.root != kNoNode &&
                            first_opaque_node(probe, parsed_probe.root) == kNoNode;
    if (expression) return live_wrapper_source(token, probe, parsed_probe.root, function_name);
    Ast script(token);
    const ParseResult parsed_script = parse_script(script);
    if (!parsed_script.ok || first_opaque_node(script, parsed_script.root) != kNoNode) return {};
    return live_script_wrapper_source(token, script, parsed_script.root, function_name);
}
} // namespace

bool live_value_serializable(const Value& value) { return live_value_allowed(value, 0); }

bool live_value_contains_function(const Value& value, int depth) {
    if (depth > 128) return true;
    switch (value.kind()) {
        case Kind::Function: return true;
        case Kind::Array: {
            for (const Value& item : array_items(value))
                if (live_value_contains_function(item, depth + 1)) return true;
            return false;
        }
        case Kind::Object: {
            for (const auto& entry : object_entries(value))
                if (live_value_contains_function(entry.second, depth + 1)) return true;
            return false;
        }
        default: return false;
    }
}

Status collect_live_environment(const Context& context, std::string_view token, const Value& environment,
                                LiveEnvironment& out, std::string& error) {
    const auto fail = [&](std::string message) {
        error = message.rfind("inject: ", 0) == 0 ? std::move(message) : "inject: " + std::move(message);
        return Status::Error;
    };
    std::vector<RawLiveBinding> raw;
    if (const Value* omitted = field(environment, kOmittedNamesKey); omitted && omitted->is(Kind::Array))
        for (const Value& item : array_items(*omitted))
            if (item.is(Kind::String)) out.protected_names.emplace_back(string_view_of(item));
    if (const Value* descriptors = field(environment, kLiveBindingsKey); descriptors && descriptors->is(Kind::Array)) {
        for (const Value& descriptor : array_items(*descriptors)) {
            if (!descriptor.is(Kind::Object)) return fail("caller environment descriptor is invalid");
            const Value* name = field(descriptor, "name");
            const Value* mode = field(descriptor, "mode");
            if (!name || !name->is(Kind::String) || !mode || !mode->is(Kind::Int))
                return fail("caller environment descriptor is invalid");
            RawLiveBinding binding;
            binding.name = std::string(string_view_of(*name));
            binding.global = mode->as_int() != 0;
            if (const Value* value = field(descriptor, "value"); value) binding.value = *value;
            if (const Value* slot = field(descriptor, "slot"); slot && slot->is(Kind::Int))
                binding.slot = static_cast<std::uint16_t>(slot->as_int());
            if (const Value* slot = field(descriptor, "type_slot"); slot && slot->is(Kind::Int))
                binding.type_slot = static_cast<std::uint16_t>(slot->as_int());
            if (const Value* kinds = field(descriptor, "kinds"); kinds && kinds->is(Kind::Int))
                binding.kinds = static_cast<std::uint32_t>(kinds->as_int());
            const auto flag = [&](std::string_view key) {
                const Value* value = field(descriptor, key);
                return value && value->is(Kind::Bool) && value->as_bool();
            };
            binding.readonly = flag("readonly");
            binding.const_array = flag("const_array");
            binding.const_scalar = flag("const_scalar");
            binding.commit = flag("commit");
            raw.push_back(std::move(binding));
        }
    }

    if (context.caller_globals) out.globals = *context.caller_globals;
    if (context.caller_global_ready) out.ready = *context.caller_global_ready;
    out.bindings.reserve(raw.size());
    for (RawLiveBinding& binding : raw) {
        Value current;
        if (binding.global) {
            const Value* value = caller_global(context, binding.slot);
            if (value) current = *value;
        } else {
            if (!binding.value.is(Kind::Cell)) {
                binding.live = false;
                binding.initial = current;
                out.protected_names.push_back(binding.name);
                out.bindings.push_back(std::move(binding));
                continue;
            }
            current = cell_load(binding.value);
        }
        binding.initial = current;
        if (!live_value_allowed(current, 0)) {
            binding.live = false;
            out.protected_names.push_back(binding.name);
        }
        out.bindings.push_back(std::move(binding));
    }
    if (!out.protected_names.empty()) {
        std::sort(out.protected_names.begin(), out.protected_names.end());
        out.protected_names.erase(std::unique(out.protected_names.begin(), out.protected_names.end()),
                                  out.protected_names.end());
        for (const std::string& name : out.protected_names)
            if (token_mentions_identifier(token, name))
                return fail("binding '" + name + "' is not available to an injected expression");
    }
    out.wrapper = make_wrapper(token);
    if (out.wrapper.empty()) return fail("source the VM parser does not structure");
    return Status::Ok;
}

} // namespace nift::rt::natives
