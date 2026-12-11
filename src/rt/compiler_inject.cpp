#include "rt/compiler_inject.h"
#include "rt/native.h"
#include "rt/aggregate.h"
#include "rt/build.h"
#include "rt/atom.h"
#include "rt/reserved_names.h"
#include "rt/string.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// R4: inject(path) reads JSON without a caller snapshot. Only a non-JSON source
// (or a top-level JSON string with interpolation) builds a live caller
// environment and runs the Runtime 2.0 compiler/VM against cells and plain
// global slots that alias the caller's bindings. Names that cannot be carried
// safely (handles and other opaque values) are recorded for a pre-evaluation
// refusal, never silently dropped or rebound to a same-named built-in.
namespace nift::rt::detail {

namespace {
thread_local const std::vector<std::string>* inherited_protected_names = nullptr;
} // namespace

void set_inject_protected_names(const std::vector<std::string>* names) {
    inherited_protected_names = names;
}

const std::vector<std::string>* inject_protected_names() { return inherited_protected_names; }

namespace {
constexpr std::string_view kOmittedNamesKey = "\x1enift:inject:omitted";
constexpr std::string_view kLiveBindingsKey = "\x1enift:inject:live";
constexpr std::string_view kResultKey = "\x1enift:inject:result";
constexpr std::string_view kCommitKey = "\x1enift:inject:commit";
constexpr std::size_t kLiveScopeLimit = 1024;

bool usable_binding_name(std::string_view name) {
    if (name.empty()) return false;
    const auto first = static_cast<unsigned char>(name.front());
    if (!(std::isalpha(first) || first == '_')) return false;
    for (const unsigned char c : name)
        if (!(std::isalnum(c) || c == '_')) return false;
    return true;
}

struct LiveDescriptor {
    std::string_view name;
    Binding binding;
    bool global_slot = false;
    bool commit = false;
};

bool put_key(FunctionBuilder& fb, std::uint16_t object, std::string_view key, std::uint16_t value) {
    const Atom atom = nift::rt::atom(std::string(key));
    if (atom.id > 0xffff) return false;
    fb.emit(OpCode::ObjectSet, object, static_cast<std::uint16_t>(atom.id), value);
    return true;
}

bool put_string(FunctionBuilder& fb, std::uint16_t object, std::string_view key, std::string_view value,
                std::uint16_t scratch) {
    std::uint16_t constant = 0;
    if (!fb.constant(make_string(std::string(value)), constant)) return false;
    fb.emit(OpCode::LoadK, scratch, static_cast<std::uint16_t>(constant & ~kConstantBit));
    return put_key(fb, object, key, scratch);
}

bool put_int(FunctionBuilder& fb, std::uint16_t object, std::string_view key, std::int64_t value,
             std::uint16_t scratch) {
    if (value >= 0 && value <= 0xffff) {
        fb.emit(OpCode::LoadI, scratch, static_cast<std::uint16_t>(value));
    } else {
        std::uint16_t constant = 0;
        if (!fb.constant(Value::integer(value), constant)) return false;
        fb.emit(OpCode::LoadK, scratch, static_cast<std::uint16_t>(constant & ~kConstantBit));
    }
    return put_key(fb, object, key, scratch);
}

bool put_bool(FunctionBuilder& fb, std::uint16_t object, std::string_view key, bool value, std::uint16_t scratch) {
    fb.emit(OpCode::LoadBool, scratch, static_cast<std::uint16_t>(value ? 1 : 0));
    return put_key(fb, object, key, scratch);
}

bool same_declaration(const Binding& a, const Binding& b) {
    return a.decl_node != kNoNode && a.decl_node == b.decl_node;
}

bool literal_json_path(std::string_view spelling) {
    if (spelling.size() < 2) return false;
    const std::string_view inner = spelling.substr(1, spelling.size() - 2);
    if (inner.size() < 5) return false;
    const auto at = inner.size() - 5;
    return inner[at] == '.' && inner[at + 1] == 'j' && inner[at + 2] == 's' &&
           inner[at + 3] == 'o' && inner[at + 4] == 'n';
}

bool skip_binding_name(const std::pair<std::string_view, Binding>& entry) {
    const std::string_view name = entry.first;
    return !usable_binding_name(name) || reserved_name(name) || entry.second.invocation ||
           entry.second.indexed_alias || entry.second.location_source;
}
} // namespace

bool UnitCompiler::inject_with_environment(const Node& node, const natives::BuiltinSpec& spec, std::uint16_t dst) {
    // Legacy treats the parenthesised text as exactly one path expression;
    // inject() and inject(path, more) reach its "expected string path" error
    // without evaluating the arguments.
    if (node.count != 1) return legacy_fatal(node, "inject: expected string path", dst);
    if (!builtin_arguments_ok(node, spec, kNoNode)) return false;
    const std::uint16_t mark = fb_->top();
    const std::uint16_t base = mark;
    if (!operand_window(base, 3)) return false;
    const Node& path = ast_.at(ast_.list(node)[0]);
    bool raw_path = false;
    Value raw_value;
    if (path.kind == NodeKind::String && path.count == 0) {
        const auto spelling = text(path);
        if (spelling.size() >= 2 && (spelling.front() == '"' || spelling.front() == '\'') &&
            spelling.back() == spelling.front()) {
            raw_value = make_string(std::string(spelling.substr(1, spelling.size() - 2)));
            raw_path = true;
        }
    }
    // The source's JSON/non-JSON classification is a runtime property. A
    // directly spelled .json path is left on the JSON fast path without
    // forcing caller lambda bodies to compile; computed paths and other
    // spellings may reach the live expression branch.
    if (!raw_path || !literal_json_path(text(path))) inject_dynamic_calls_ = true;
    if (raw_path) {
        std::uint16_t k = 0;
        if (!fb_->constant(raw_value, k)) return builder_ok();
        fb_->set_offset(path.begin);
        fb_->emit(OpCode::LoadK, base, static_cast<std::uint16_t>(k & ~kConstantBit));
    } else if (!window_value(ast_.list(node)[0], base)) {
        return false;
    }

    // Prepare reads the file, traces/observes the Host read and classifies the
    // source. It returns [is_json, value_or_source] so the caller environment
    // is constructed only on the expression branch.
    fb_->set_offset(site(node));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::InjectPrepare)), 1);
    fb_->emit(OpCode::Move, static_cast<std::uint16_t>(base + 1), base);
    fb_->emit(OpCode::CallNative, static_cast<std::uint16_t>(base + 1),
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::ArrFirst)), 1);
    const std::size_t to_expression = fb_->emit(OpCode::JmpFalse, static_cast<std::uint16_t>(base + 1));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::ArrLast)), 1);
    const std::size_t done = fb_->emit(OpCode::Jmp);
    if (!fb_->patch(to_expression, fb_->here())) return builder_ok();

    // Expression branch: source, then the live caller environment.
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::ArrLast)), 1);
    return inject_live_environment(node, base, done, mark, dst);
}

bool UnitCompiler::inject_named_callables(std::uint16_t descriptors,
                                          const std::unordered_map<std::string_view, Binding>& names) {
    // Caller named functions that are not lexical value bindings are ordinary
    // callables too. Their values are read-only in the child scope.
    for (const auto& function : plan_.index) {
        if (names.count(function.first) != 0) continue;
        const std::uint16_t entry_mark = fb_->top();
        std::uint16_t object = 0, scratch = 0, function_reg = 0, type_reg = 0, cell = 0;
        if (!temp(object) || !temp(scratch) || !temp(function_reg) || !temp(type_reg) || !temp(cell))
            return false;
        fb_->emit(OpCode::NewObject, object);
        if (!put_string(*fb_, object, "name", function.first, scratch)) return false;
        if (!put_int(*fb_, object, "mode", 0, scratch)) return false;
        fb_->emit(OpCode::LoadFunction, function_reg, function.second);
        std::uint16_t untyped = 0;
        if (!fb_->constant(Value::integer(-1), untyped)) return false;
        fb_->emit(OpCode::LoadK, type_reg, static_cast<std::uint16_t>(untyped & ~kConstantBit));
        fb_->emit(OpCode::NewCell, cell, function_reg, type_reg);
        if (!put_key(*fb_, object, "value", cell)) return false;
        std::uint16_t kinds = 0;
        if (!fb_->constant(Value::integer(static_cast<std::int64_t>(kKindFunction)), kinds)) return false;
        fb_->emit(OpCode::LoadK, scratch, static_cast<std::uint16_t>(kinds & ~kConstantBit));
        if (!put_key(*fb_, object, "kinds", scratch)) return false;
        if (!put_bool(*fb_, object, "readonly", true, scratch)) return false;
        if (!put_bool(*fb_, object, "const_array", false, scratch)) return false;
        if (!put_bool(*fb_, object, "const_scalar", false, scratch)) return false;
        if (!put_bool(*fb_, object, "commit", false, scratch)) return false;
        fb_->emit(OpCode::Push, descriptors, object);
        fb_->release_to(entry_mark);
    }
    return true;
}

bool UnitCompiler::inject_snapshot_environment(const Node& node, std::uint16_t base, std::uint16_t done,
                                               std::uint16_t mark, std::uint16_t dst) {
    // A very large caller scope keeps the bounded R10 snapshot contract: the
    // JSON branch is unchanged, and a non-JSON source over this bound is
    // evaluated by the established read-only snapshot evaluator.
    std::vector<std::pair<std::string_view, Binding>> visible;
    scopes_.all(visible);
    std::unordered_map<std::string_view, Binding> names;
    for (const auto& entry : visible) names[entry.first] = entry.second;
    for (const auto& entry : session_bindings_) names.emplace(entry.first, entry.second);
    for (const auto& entry : top_level_bindings_) names.emplace(entry.first, entry.second);
    for (const auto& entry : global_bindings_) names.emplace(entry.first, entry.second);
    build::Array omitted_builder;
    std::unordered_set<std::string> protected_names;
    const auto protect = [&](std::string_view name) {
        if (name.empty() || !protected_names.insert(std::string(name)).second) return;
        omitted_builder.push(make_string(std::string(name)));
    };
    if (const auto* inherited = inject_protected_names())
        for (const std::string& name : *inherited) protect(name);
    protect("args");
    protect("cmd");
    for (const auto& function : plan_.index) protect(function.first);
    std::vector<std::string_view> ordered;
    for (const auto& entry : names) {
        if (skip_binding_name(entry)) { protect(entry.first); continue; }
        ordered.push_back(entry.first);
    }
    std::sort(ordered.begin(), ordered.end());
    const std::uint16_t env = static_cast<std::uint16_t>(base + 1);
    fb_->emit(OpCode::NewObject, env);
    for (const std::string_view name : ordered) {
        const std::uint16_t before = fb_->top();
        std::uint16_t value = 0;
        if (!read_binding(names[name], value)) return false;
        const Atom key = atom(std::string(name));
        if (key.id > 0xffff) return false;
        const std::size_t at = fb_->emit(OpCode::ObjectSet, env, static_cast<std::uint16_t>(key.id), value);
        fb_->mark_internal_env(fb_->note(at, std::string()));
        fb_->release_to(before);
    }
    std::uint16_t omitted_constant = 0;
    Value omitted = std::move(omitted_builder).publish();
    if (!fb_->constant(omitted, omitted_constant)) return builder_ok();
    fb_->emit(OpCode::LoadK, static_cast<std::uint16_t>(base + 2),
              static_cast<std::uint16_t>(omitted_constant & ~kConstantBit));
    const Atom omitted_key = atom(std::string(kOmittedNamesKey));
    if (omitted_key.id > 0xffff) return false;
    const std::size_t omitted_at = fb_->emit(OpCode::ObjectSet, env, static_cast<std::uint16_t>(omitted_key.id),
                                             static_cast<std::uint16_t>(base + 2));
    fb_->mark_internal_env(fb_->note(omitted_at, std::string()));
    fb_->release_to(static_cast<std::uint16_t>(base + 2));
    fb_->set_offset(site(node));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::InjectEval)), 2);
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    fb_->release_to(mark);
    return builder_ok();
}

bool UnitCompiler::inject_live_environment(const Node& node, std::uint16_t base, std::uint16_t done,
                                           std::uint16_t mark, std::uint16_t dst) {
    std::vector<std::pair<std::string_view, Binding>> visible;
    scopes_.all(visible);
    std::unordered_map<std::string_view, Binding> names;
    for (const auto& entry : visible) names[entry.first] = entry.second;
    for (const auto& entry : session_bindings_) names.emplace(entry.first, entry.second);
    for (const auto& entry : top_level_bindings_) names.emplace(entry.first, entry.second);
    for (const auto& entry : global_bindings_) names.emplace(entry.first, entry.second);
    build::Array omitted_builder;
    std::unordered_set<std::string> protected_names;
    const auto protect = [&](std::string_view name) {
        if (name.empty() || !protected_names.insert(std::string(name)).second) return;
        omitted_builder.push(make_string(std::string(name)));
    };
    if (const auto* inherited = inject_protected_names())
        for (const std::string& name : *inherited) protect(name);
    protect("args");
    protect("cmd");
    std::vector<std::string_view> ordered;
    for (const auto& entry : names) {
        if (skip_binding_name(entry)) { protect(entry.first); continue; }
        ordered.push_back(entry.first);
    }
    std::sort(ordered.begin(), ordered.end());
    if (ordered.size() > kLiveScopeLimit)
        return inject_snapshot_environment(node, base, done, mark, dst);

    const std::uint16_t env = static_cast<std::uint16_t>(base + 1);
    fb_->emit(OpCode::NewObject, env);
    const std::uint16_t descriptors = static_cast<std::uint16_t>(base + 2);
    fb_->emit(OpCode::NewArray, descriptors, 0, 0);
    std::vector<LiveDescriptor> live;
    live.reserve(ordered.size());
    for (const std::string_view name : ordered) {
        const Binding binding = names[name];
        const std::uint16_t entry_mark = fb_->top();
        std::uint16_t object = 0, scratch = 0, cell = 0;
        if (!temp(object) || !temp(scratch)) return false;
        fb_->emit(OpCode::NewObject, object);
        if (!put_string(*fb_, object, "name", name, scratch)) return false;
        bool global_slot = binding.global && !binding.cell && !binding.upvalue;
        Binding slot_binding = binding;
        if (!global_slot && !binding.cell && !binding.upvalue) {
            const auto top = top_level_bindings_.find(name);
            if (top != top_level_bindings_.end() && same_declaration(binding, top->second)) {
                global_slot = true; slot_binding = top->second;
            } else {
                const auto global = global_bindings_.find(name);
                if (global != global_bindings_.end() && same_declaration(binding, global->second)) {
                    global_slot = true; slot_binding = global->second;
                }
            }
        }
        const bool const_binding = binding.readonly || binding.const_scalar || binding.const_array;
        bool commit = false;
        if (global_slot) {
            if (!put_int(*fb_, object, "mode", 1, scratch)) return false;
            if (!put_int(*fb_, object, "slot", slot_binding.reg, scratch)) return false;
            if (!put_int(*fb_, object, "type_slot", slot_binding.type_reg, scratch)) return false;
            commit = !const_binding;
        } else {
            if (!put_int(*fb_, object, "mode", 0, scratch)) return false;
            if (binding.cell || binding.upvalue) {
                if (!binding_cell(binding, cell)) return false;
            } else {
                std::uint16_t value = 0, type_temp = 0, untyped = 0;
                if (!read_binding(binding, value) || !temp(type_temp) || !temp(cell)) return false;
                if (!fb_->constant(Value::integer(-1), untyped)) return false;
                fb_->emit(OpCode::BindType, type_temp, value, untyped);
                fb_->emit(OpCode::NewCell, cell, value, type_temp);
                commit = !const_binding;
            }
            if (!put_key(*fb_, object, "value", cell)) return false;
        }
        std::uint16_t kinds = 0;
        if (!fb_->constant(Value::integer(static_cast<std::int64_t>(binding.decl_kinds)), kinds)) return false;
        fb_->emit(OpCode::LoadK, scratch, static_cast<std::uint16_t>(kinds & ~kConstantBit));
        if (!put_key(*fb_, object, "kinds", scratch)) return false;
        if (!put_bool(*fb_, object, "readonly", binding.readonly, scratch)) return false;
        if (!put_bool(*fb_, object, "const_array", binding.const_array, scratch)) return false;
        if (!put_bool(*fb_, object, "const_scalar", binding.const_scalar, scratch)) return false;
        if (!put_bool(*fb_, object, "commit", commit, scratch)) return false;
        fb_->emit(OpCode::Push, descriptors, object);
        live.push_back({name, global_slot ? slot_binding : binding, global_slot, commit});
        fb_->release_to(entry_mark);
    }
    if (!inject_named_callables(descriptors, names)) return false;

    const Atom live_key = atom(std::string(kLiveBindingsKey));
    if (live_key.id > 0xffff) return false;
    fb_->emit(OpCode::ObjectSet, env, static_cast<std::uint16_t>(live_key.id), descriptors);
    std::uint16_t omitted_constant = 0;
    Value omitted = std::move(omitted_builder).publish();
    if (!fb_->constant(omitted, omitted_constant)) return builder_ok();
    fb_->emit(OpCode::LoadK, static_cast<std::uint16_t>(base + 2),
              static_cast<std::uint16_t>(omitted_constant & ~kConstantBit));
    const Atom omitted_key = atom(std::string(kOmittedNamesKey));
    if (omitted_key.id > 0xffff) return false;
    const std::size_t omitted_at = fb_->emit(OpCode::ObjectSet, env, static_cast<std::uint16_t>(omitted_key.id),
                                             static_cast<std::uint16_t>(base + 2));
    fb_->mark_internal_env(fb_->note(omitted_at, std::string()));
    fb_->release_to(static_cast<std::uint16_t>(base + 2));

    fb_->set_offset(site(node));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::InjectEval)), 2);
    const std::uint16_t wrapper = base;
    const std::uint16_t result_reg = static_cast<std::uint16_t>(base + 1);
    const std::uint16_t commit_reg = static_cast<std::uint16_t>(base + 2);
    if (!operand_window(base, 4)) return false;
    const Atom result_key = atom(std::string(kResultKey));
    const Atom commit_key = atom(std::string(kCommitKey));
    if (result_key.id > 0xffff || commit_key.id > 0xffff) return false;
    fb_->emit(OpCode::GetMember, result_reg, wrapper, static_cast<std::uint16_t>(result_key.id));
    fb_->emit(OpCode::GetMember, commit_reg, wrapper, static_cast<std::uint16_t>(commit_key.id));
    std::uint16_t untyped = 0;
    if (!fb_->constant(Value::integer(-1), untyped)) return false;
    for (const LiveDescriptor& entry : live) {
        if (!entry.commit) continue;
        const Atom name_key = atom(std::string(entry.name));
        if (name_key.id > 0xffff) return false;
        std::uint16_t value = 0;
        if (!temp(value)) return false;
        fb_->emit(OpCode::GetMember, value, commit_reg, static_cast<std::uint16_t>(name_key.id));
        store_binding(entry.binding, value, untyped);
        fb_->release_to(static_cast<std::uint16_t>(base + 3));
    }
    fb_->emit(OpCode::Move, base, result_reg);
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    fb_->release_to(mark);
    return builder_ok();
}

} // namespace nift::rt::detail
