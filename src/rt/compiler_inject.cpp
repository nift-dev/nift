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
// (or a top-level JSON string with interpolation) builds the literal caller
// snapshot and runs the bounded expression evaluator. Caller callables and
// other untranslatable names are passed to the evaluator as a protection list:
// a token that mentions one is refused before evaluation, never rebound to a
// same-named built-in (including nested inject, which would be a Host read).
namespace nift::rt::detail {

namespace {
thread_local const std::vector<std::string>* inherited_protected_names = nullptr;
} // namespace

void set_inject_protected_names(const std::vector<std::string>* names) {
    inherited_protected_names = names;
}

const std::vector<std::string>* inject_protected_names() { return inherited_protected_names; }

namespace {
constexpr std::string_view kOmittedNamesKey = "\x1fnift:inject:omitted";

bool usable_binding_name(std::string_view name) {
    if (name.empty()) return false;
    const auto first = static_cast<unsigned char>(name.front());
    if (!(std::isalpha(first) || first == '_')) return false;
    for (const unsigned char c : name)
        if (!(std::isalnum(c) || c == '_')) return false;
    return true;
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
    if (raw_path) {
        std::uint16_t k = 0;
        if (!fb_->constant(raw_value, k)) return builder_ok();
        fb_->set_offset(path.begin);
        fb_->emit(OpCode::LoadK, base, static_cast<std::uint16_t>(k & ~kConstantBit));
    } else if (!window_value(ast_.list(node)[0], base)) {
        return false;
    }

    // Prepare reads the file, traces/observes the Host read and classifies the
    // source. It returns [is_json, value_or_source] so the caller snapshot is
    // constructed only on the expression branch.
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

    // Expression branch: source, then the caller snapshot and protection list.
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::ArrLast)), 1);
    const std::uint16_t env = static_cast<std::uint16_t>(base + 1);
    fb_->emit(OpCode::NewObject, env);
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
    for (const auto& function : plan_.index) protect(function.first);
    if (const auto* inherited = inject_protected_names())
        for (const std::string& name : *inherited) protect(name);
    protect("args");
    protect("cmd");
    for (const auto& entry : names) {
        const std::string_view name = entry.first;
        if (!usable_binding_name(name) || reserved_name(name) || entry.second.invocation ||
            entry.second.indexed_alias || entry.second.location_source)
            protect(name);
    }
    std::uint16_t omitted_constant = 0;
    Value omitted = std::move(omitted_builder).publish();
    if (!fb_->constant(omitted, omitted_constant)) return builder_ok();
    fb_->emit(OpCode::LoadK, static_cast<std::uint16_t>(base + 2),
              static_cast<std::uint16_t>(omitted_constant & ~kConstantBit));
    const Atom omitted_key = atom(kOmittedNamesKey);
    if (omitted_key.id <= 0xffff)
        fb_->emit(OpCode::ObjectSet, env, static_cast<std::uint16_t>(omitted_key.id),
                  static_cast<std::uint16_t>(base + 2));
    fb_->release_to(static_cast<std::uint16_t>(base + 2));

    std::vector<std::string_view> ordered;
    ordered.reserve(names.size());
    for (const auto& entry : names) {
        const std::string_view name = entry.first;
        if (!usable_binding_name(name) || reserved_name(name) || entry.second.invocation ||
            entry.second.indexed_alias || entry.second.location_source)
            continue;
        ordered.push_back(name);
    }
    std::sort(ordered.begin(), ordered.end());
    for (const std::string_view name : ordered) {
        const Binding& binding = names[name];
        const std::uint16_t before = fb_->top();
        std::uint16_t value = 0;
        if (!read_binding(binding, value)) return false;
        const Atom key = atom(name);
        if (key.id <= 0xffff)
            fb_->emit(OpCode::ObjectSet, env, static_cast<std::uint16_t>(key.id), value);
        fb_->release_to(before);
    }
    fb_->set_offset(site(node));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::InjectEval)), 2);
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    fb_->release_to(mark);
    return builder_ok();
}

} // namespace nift::rt::detail
