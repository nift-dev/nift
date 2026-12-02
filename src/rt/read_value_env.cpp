#include "rt/read_value_env.h"
// rt-lint: cold-file read_val environment placeholder construction/substitution

#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/build.h"
#include "rt/compiler.h"
#include "rt/natives/format_methods.h"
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

} // namespace

void substitute_constants(Program& program, const EnvironmentText& env) {
    for (auto& proto : program.protos) {
        if (!proto) continue;
        for (Value& constant : proto->constants)
            constant = resolve_placeholders(constant, env, 0);
    }
    patch_object_keys(program, env);
}

} // namespace nift::rt::natives
