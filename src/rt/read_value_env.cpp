#include "rt/read_value_env.h"
// rt-lint: cold-file read_val environment placeholder construction/substitution

#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/build.h"
#include "rt/compiler.h"
#include "rt/natives/format_methods.h"
#include "rt/reserved_names.h"
#include "rt/string.h"

namespace nift::rt::natives {

std::string EnvironmentText::placeholder() {
    for (;;) {
        ++next;
        std::string candidate = prefix + std::to_string(next) + "__";
        // Hard guarantee: a placeholder never occurs in the user's token, so
        // a literal string or object key in the token can never match one.
        if (token_text.find(candidate) == std::string::npos) return candidate;
    }
}

bool append_environment_literal(const Value& value, int depth, std::string& out, EnvironmentText& env,
                                std::string& error) {
    if (depth > 128) { error = "read_val: environment value is too deep"; return false; }
    if (out.size() >= env.limit) { error = "read_val: snapshot budget exceeded"; return false; }
    switch (value.kind()) {
        case Kind::String: {
            const std::string key = env.placeholder();
            if (out.size() + key.size() + 2 > env.limit) {
                error = "read_val: snapshot budget exceeded";
                return false;
            }
            env.strings.emplace(key, value);
            out.push_back('"');
            out.append(key);
            out.push_back('"');
            return true;
        }
        case Kind::Array: {
            out.push_back('[');
            bool first = true;
            for (const Value& item : array_items(value)) {
                if (!first) out.push_back(',');
                first = false;
                if (!append_environment_literal(item, depth + 1, out, env, error)) return false;
            }
            out.push_back(']');
            return true;
        }
        case Kind::Object: {
            out.push_back('{');
            bool first = true;
            for (const auto& entry : object_entries(value)) {
                if (!first) out.push_back(',');
                first = false;
                const std::string key = env.placeholder();
                env.keys.emplace(key, std::string(atom_text(entry.first)));
                out.push_back('"');
                out.append(key);
                out += "\":";
                if (!append_environment_literal(entry.second, depth + 1, out, env, error)) return false;
            }
            out.push_back('}');
            return true;
        }
        case Kind::Null: case Kind::Bool: case Kind::Int: case Kind::Double: case Kind::Decimal: {
            bool internal = false;
            const std::size_t mark = out.size();
            if (!serialize(value, false, out, error, internal)) return false;
            if (out.size() > env.limit) {
                out.resize(mark);
                error = "read_val: snapshot budget exceeded";
                return false;
            }
            return true;
        }
        default:
            return false;
    }
}

namespace {

bool has_placeholder(const Value& value, const EnvironmentText& env, int depth) {
    if (depth > 128) return false;
    if (value.is(Kind::String))
        return env.strings.count(std::string(string_view_of(value))) != 0;
    if (value.is(Kind::Array)) {
        for (const Value& item : array_items(value))
            if (has_placeholder(item, env, depth + 1)) return true;
    } else if (value.is(Kind::Object)) {
        for (const auto& entry : object_entries(value))
            if (env.keys.count(std::string(atom_text(entry.first))) != 0 ||
                has_placeholder(entry.second, env, depth + 1)) return true;
    }
    return false;
}

Value resolve_placeholders(const Value& value, const EnvironmentText& env, int depth) {
    if (depth > 128) return value;
    if (value.is(Kind::String)) {
        const auto found = env.strings.find(std::string(string_view_of(value)));
        return found == env.strings.end() ? value : found->second;
    }
    if (value.is(Kind::Array)) {
        if (!has_placeholder(value, env, depth)) return value;
        build::Array out(array_size(value));
        for (const Value& item : array_items(value))
            out.push(resolve_placeholders(item, env, depth + 1));
        return std::move(out).publish();
    }
    if (value.is(Kind::Object)) {
        if (!has_placeholder(value, env, depth)) return value;
        build::Object out;
        for (const auto& entry : object_entries(value)) {
            std::string key(atom_text(entry.first));
            const auto mapped = env.keys.find(key);
            if (mapped != env.keys.end()) key = mapped->second;
            out.set(atom(key), resolve_placeholders(entry.second, env, depth + 1));
        }
        return std::move(out).publish();
    }
    return value;
}

void patch_object_keys(Program& program, const EnvironmentText& env) {
    if (env.keys.empty()) return;
    for (auto& proto : program.protos) {
        if (!proto) continue;
        for (Instr& in : proto->code) {
            if (in.op != OpCode::ObjectSet) continue;
            const auto mapped = env.keys.find(std::string(atom_text(Atom{in.b})));
            if (mapped == env.keys.end()) continue;
            const Atom key = atom(mapped->second);
            if (key.id <= 0xffff) in.b = static_cast<std::uint16_t>(key.id);
        }
    }
}



namespace {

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


constexpr std::string_view kOmittedNamesKey = "\x1enift:inject:omitted";

std::string omitted_reason(std::string_view name, std::string_view fallback) {
    if (reserved_invocation_name(name))
        return "the script invocation binding is not available to injected expressions";
    if (reserved_name(name)) return "this reserved language name is not available to injected expressions";
    return std::string(fallback);
}

} // namespace

} // namespace

// A compiler-supplied list of caller names that must never resolve to a
// built-in: caller-defined callables and bindings the snapshot cannot carry.
bool build_environment_source(const Value& environment, std::string_view token, EnvironmentText& env,
                              std::size_t budget, std::string& source, std::vector<OmittedBinding>& omitted,
                              std::string& error) {
    std::size_t remaining = budget;
    // Caller-defined callables and other names the compiler refuses are listed
    // separately. They are never declared (which would shadow a same-named
    // built-in only after evaluation began) and a token that mentions one is
    // refused before any evaluation.
    for (const auto& entry : object_entries(environment)) {
        if (atom_text(entry.first) != kOmittedNamesKey || !entry.second.is(Kind::Array)) continue;
        for (const Value& item : array_items(entry.second)) {
            if (!item.is(Kind::String)) continue;
            const std::string name(string_view_of(item));
            omitted.push_back({name, omitted_reason(name, "a caller callable or binding is not available")});
        }
    }
    for (const auto& entry : object_entries(environment)) {
        const std::string_view name = atom_text(entry.first);
        if (name == kOmittedNamesKey) continue;
        if (!valid_binding_name(name) || reserved_name(name)) {
            omitted.push_back({std::string(name), omitted_reason(name, "not a usable binding name")});
            continue;
        }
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

void collect_environment_protected_names(const Value& environment, std::vector<std::string>& out) {
    for (const auto& entry : object_entries(environment)) {
        if (atom_text(entry.first) != kOmittedNamesKey || !entry.second.is(Kind::Array)) continue;
        for (const Value& item : array_items(entry.second))
            if (item.is(Kind::String)) out.emplace_back(string_view_of(item));
    }
    for (const auto& entry : object_entries(environment)) {
        const std::string_view name = atom_text(entry.first);
        if (name == kOmittedNamesKey) continue;
        if (!valid_binding_name(name) || reserved_name(name) || !environment_serializable(entry.second, 0))
            out.emplace_back(name);
    }
}

void substitute_constants(Program& program, const EnvironmentText& env) {
    for (auto& proto : program.protos) {
        if (!proto) continue;
        for (Value& constant : proto->constants)
            constant = resolve_placeholders(constant, env, 0);
    }
    patch_object_keys(program, env);
}

} // namespace nift::rt::natives
