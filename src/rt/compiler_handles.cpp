#include "rt/compiler_handles.h"
#include "rt/compiler_handle_callbacks.h"
#include "rt/atom.h"
#include "rt/builtin_bind.h"
#include "rt/collection.h"
#include "rt/compiler_keyed.h"
#include "rt/native.h"
#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>
// CP17/R10: calls, returns, captures and stream results carry handles; aggregates,
// rendering, comparison and native/cross-isolate sinks stay refused.
namespace nift::rt::detail {
namespace {
// Session units keep the established capture barrier; ordinary scripts use lexical cells.
struct FunctionOwner {
    NodeId parent = kNoNode;  // index, not node id
    std::unordered_set<std::string_view> decls;
};
void collect_function_owners(const Ast& ast, NodeId id, std::size_t owner, std::vector<FunctionOwner>& owners,
                             std::vector<std::size_t>& node_owner) {
    if (id == kNoNode || id >= ast.size()) return;
    node_owner[id] = owner;
    const Node& n = ast.at(id);
    if (n.kind == NodeKind::FnDecl || n.kind == NodeKind::Lambda) {
        const std::size_t inner = static_cast<std::size_t>(id) + 1u;
        owners[inner].parent = owner;
        const NodeId* params = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) {
            node_owner[params[k]] = inner;
            owners[inner].decls.insert(ast.text(ast.at(params[k])));
        }
        collect_function_owners(ast, n.b, inner, owners, node_owner);
        return;
    }
    if (n.kind == NodeKind::Declare && n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident)
        owners[owner].decls.insert(ast.text(ast.at(n.a)));
    if (n.kind == NodeKind::For) {
        const NodeId* names = ast.list(ast.at(n.a));
        for (std::uint32_t k = 0; k < ast.at(n.a).count; ++k) owners[owner].decls.insert(ast.text(ast.at(names[k])));
    }
    if (n.kind == NodeKind::Try && n.b != kNoNode) owners[owner].decls.insert(ast.text(ast.at(n.b)));
    for (NodeId child : {n.a, n.b, n.c}) collect_function_owners(ast, child, owner, owners, node_owner);
    const NodeId* list = ast.list(n);
    for (std::uint32_t k = 0; k < n.count; ++k) collect_function_owners(ast, list[k], owner, owners, node_owner);
}
bool handle_read_crosses_function(const Ast& ast, NodeId id, const std::vector<std::size_t>& node_owner,
                                  const std::vector<FunctionOwner>& owners) {
    if (ast.at(id).kind != NodeKind::Ident) return false;
    const std::size_t owner = node_owner[id];
    const std::string_view name = ast.text(ast.at(id));
    if (owners[owner].decls.count(name) != 0) return false;
    for (std::size_t parent = owners[owner].parent; parent != kNoNode; parent = owners[parent].parent)
        if (owners[parent].decls.count(name) != 0) return true;
    return false;
}
bool contains_interpolated_literal(const Ast& ast, NodeId id) {
    if (id == kNoNode) return false;
    const Node& n = ast.at(id);
    if (n.kind == NodeKind::String && n.count != 0) return true;
    if (contains_interpolated_literal(ast, n.a) || contains_interpolated_literal(ast, n.b) ||
        contains_interpolated_literal(ast, n.c))
        return true;
    const NodeId* list = ast.list(n);
    for (std::uint32_t k = 0; k < n.count; ++k)
        if (contains_interpolated_literal(ast, list[k])) return true;
    return false;
}
bool inside_thread_argument(const Ast& ast, NodeId id, const std::vector<NodeId>& parent, const UnitPlan& plan) {
    NodeId current = id;
    while (current < parent.size()) {
        const NodeId p = parent[current];
        if (p == kNoNode) return false;
        const Node& pn = ast.at(p);
        if (pn.kind == NodeKind::Array || pn.kind == NodeKind::Object || pn.kind == NodeKind::Property) {
            current = p;
            continue;
        }
        if (pn.kind != NodeKind::Call || pn.a == kNoNode) return false;
        const Node& callee = ast.at(pn.a);
        if (callee.kind != NodeKind::Ident || ast.text(callee) != "thread")  // rt-lint: allow-string-compare compile
            return false;
        if (plan.index.count("thread") != 0) return false;  // a user function shadows the built-in
        const NodeId* args = ast.list(pn);
        for (std::uint32_t k = 0; k < pn.count; ++k)
            if (args[k] == current) return true;
        return false;
    }
    return false;
}
bool aggregate_mutator(KindSet receiver, std::string_view method) {
    if ((receiver & kKindArray) && collection_method(method) >= 0 &&
        collection_method(method) != static_cast<int>(CollectionMethod::Reduce)) return true;
    if (receiver & kKindMap) return keyed_mutator(kKindMap, method) >= 0;
    if (receiver & kKindSet) return keyed_mutator(kKindSet, method) >= 0;
    if (receiver & kKindStack) return keyed_mutator(kKindStack, method) >= 0;
    return false;
}
// A call may receive a handle as an ordinary argument when it stays in this
// isolate: a user function or callable value. Native/built-in calls, thread()
// and async functions keep the old boundary refusal.
bool call_accepts_handle(const Ast& ast, const Node& call, const UnitPlan& plan, const UnitKinds& kinds,
                         const std::unordered_set<std::string_view>& declared) {
    const Node& callee = ast.at(call.a);
    if (callee.kind == NodeKind::Ident) {
        const std::string_view name = ast.text(callee);
        if (const auto fn = plan.index.find(name); fn != plan.index.end())
            return (ast.at(plan.functions[fn->second - 1u]).flags & kFlagAsync) == 0;
        if (name == "thread" || name == "close") return false;  // rt-lint: allow-string-compare compile time
        NativeInfo native{};
        if (lookup_native(name, native) || bind_function(name, call.count)) return false;
        return declared.count(name) != 0;  // a declared callable value, not an undefined name
    }
    if (callee.kind == NodeKind::Member) {
        const KindSet receiver = kinds.of(callee.a);
        const std::string_view method = ast.text(ast.at(callee.b));
        if (aggregate_mutator(receiver, method)) return false;  // aggregate storage
        const natives::BuiltinSpec* spec = nullptr;
        const MethodBinding binding = bind_method(receiver, method, spec);
        if (binding == MethodBinding::Bound && spec && spec->id == natives::BuiltinId::ProcessCmdPipe) return true;
        return binding == MethodBinding::NotBuiltin || binding == MethodBinding::Receiver;
    }
    return true;  // an index/call result/lambda: a dynamically bound callable
}
bool handle_position_allowed(const Ast& ast, NodeId id, const std::vector<NodeId>& parent,
                             const UnitKinds& kinds, const UnitPlan& plan,
                             const std::unordered_set<std::string_view>& declared) {
    if (ast.at(id).kind == NodeKind::Param) return true;  // a parameter declaration, not a use
    const NodeId p = id < parent.size() ? parent[id] : kNoNode;
    if (p == kNoNode) return false;
    const Node& pn = ast.at(p);
    if (handle_in_aggregate_callback(ast, id, parent, kinds, plan)) return false;
    if (pn.kind == NodeKind::ExprStmt) return true;  // a discarded handle-typed expression releases at statement end
    if (pn.kind == NodeKind::Command && (pn.a == id || pn.b == id)) return true;
    if (pn.kind == NodeKind::Binary && (pn.op == Op::StreamInsert || pn.op == Op::StreamExtract) &&
        (pn.a == id || pn.b == id)) return true;
    if ((pn.kind == NodeKind::Declare || pn.kind == NodeKind::Assign) && ast.at(pn.a).kind == NodeKind::Ident)
        return pn.a == id || pn.b == id;
    if (pn.kind == NodeKind::Return && pn.a == id) return true;
    if (pn.kind == NodeKind::Lambda && pn.b == id) return true;  // expression body: implicit return
    if (pn.kind == NodeKind::Member && pn.a == id) {
        const NodeId call = p < parent.size() ? parent[p] : kNoNode;
        if (call == kNoNode) return false;
        const Node& cn = ast.at(call);
        if (cn.kind != NodeKind::Call || cn.a != p) return false;
        const natives::BuiltinSpec* spec = nullptr;
        const auto method = ast.text(ast.at(pn.b));
        if (bind_method(kinds.of(id), method, spec) == MethodBinding::Bound) return true;
        const KindSet handle = kinds.of(id);
        if ((handle & kKindStream) && natives::find_builtin(natives::Receiver::Stream, method)) return true;
        if ((handle & kKindFile) && natives::find_builtin(natives::Receiver::File, method)) return true;
        return false;
    }
    if (pn.kind == NodeKind::Call) {
        const Node& callee = ast.at(pn.a);
        const bool named = callee.kind == NodeKind::Ident;
        const bool closes = named && ast.text(callee) == "close";  // rt-lint: allow-string-compare compile time
        if (closes && pn.count >= 1) {
            const NodeId* args = ast.list(pn);
            if (args[0] == id) return true;
        }
        if (pn.a != id && call_accepts_handle(ast, pn, plan, kinds, declared)) return true;
    }
    return false;
}
} // namespace
NodeId write_literal_argument(const Ast& ast, const Node& call, const natives::BuiltinSpec& spec) {
    const auto id = spec.id;
    if (id != natives::BuiltinId::FileWrite && id != natives::BuiltinId::FileWriteLine &&
        id != natives::BuiltinId::FileWriteVal && id != natives::BuiltinId::StreamWriteVal &&
        id != natives::BuiltinId::StreamWrite && id != natives::BuiltinId::StreamWriteLine &&
        id != natives::BuiltinId::FileAppend && id != natives::BuiltinId::FilePrepend &&
        id != natives::BuiltinId::FileInsert && id != natives::BuiltinId::FileInsertBefore &&
        id != natives::BuiltinId::FileInsertAfter && id != natives::BuiltinId::FileReplace &&
        id != natives::BuiltinId::FileReplaceOnce) return kNoNode;
    const NodeId* args = ast.list(call);
    for (std::uint32_t k = 0; k < call.count; ++k)
        if (contains_interpolated_literal(ast, args[k])) return args[k];
    return kNoNode;
}
void collect_declared_names(const Ast& ast, NodeId root, const UnitPlan& plan, const SessionCompileContext* session,
                            std::unordered_set<std::string_view>& out) {
    for (const auto& entry : plan.index) out.insert(entry.first);
    if (session) for (const auto& symbol : session->symbols) out.insert(symbol.name);
    std::vector<NodeId> stack{root};
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        if (id == kNoNode || id >= ast.size()) continue;
        const Node& n = ast.at(id);
        if (n.kind == NodeKind::Param) out.insert(ast.text(n));
        if (n.kind == NodeKind::Declare && n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident)
            out.insert(ast.text(ast.at(n.a)));
        if (n.kind == NodeKind::ForBinding) {
            const NodeId* names = ast.list(n);
            for (std::uint32_t k = 0; k < n.count; ++k) out.insert(ast.text(ast.at(names[k])));
        }
        if (n.kind == NodeKind::Try && n.b != kNoNode) out.insert(ast.text(ast.at(n.b)));
        for (NodeId child : {n.a, n.b, n.c}) stack.push_back(child);
        const NodeId* list = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) stack.push_back(list[k]);
    }
}
bool check_handle_flow(const Ast& ast, NodeId root, const UnitPlan& plan, const UnitKinds& kinds,
                       std::string& reason, std::uint32_t& offset, const SessionCompileContext* session) {
    bool has_handles = false;
    for (NodeId id = 0; id < ast.size(); ++id) has_handles = has_handles || (kinds.of(id) & kKindHandle);
    if (!has_handles) return false;
    std::unordered_set<std::string_view> declared;
    collect_declared_names(ast, root, plan, session, declared);
    std::vector<FunctionOwner> session_owners;
    std::vector<std::size_t> session_owner_of;
    if (session) {
        session_owners.resize(ast.size() + 1u);
        session_owner_of.assign(ast.size(), 0);
        collect_function_owners(ast, root, 0, session_owners, session_owner_of);
#if !defined(NIFT_SESSION_RESOURCE_MUTANT) || NIFT_SESSION_RESOURCE_MUTANT != 5
        for (const auto& symbol : session->symbols) session_owners[0].decls.insert(symbol.name);
#endif
    }
    std::vector<NodeId> parent(ast.size(), kNoNode);
    std::vector<NodeId> stack{root};
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        const Node& n = ast.at(id);
        const auto add = [&](NodeId child) {
            if (child == kNoNode || child >= parent.size() || parent[child] != kNoNode) return;
            parent[child] = id;
            stack.push_back(child);
        };
        add(n.a);
        add(n.b);
        add(n.c);
        const NodeId* list = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) add(list[k]);
    }
    for (NodeId id = 0; id < ast.size(); ++id) {
        if ((kinds.of(id) & kKindHandle) == 0) continue;
        if (session && handle_read_crosses_function(ast, id, session_owner_of, session_owners)) {
            reason = "host-handle-flow";
            offset = ast.at(id).begin;
            return true;
        }
        if (inside_thread_argument(ast, id, parent, plan)) {
            reason = "non-transferable resource: cannot transfer a managed file/stream/process handle between isolates";
            offset = ast.at(id).begin;
            return true;
        }
        if (handle_position_allowed(ast, id, parent, kinds, plan, declared)) continue;
        reason = "host-handle-flow";
        offset = ast.at(id).begin;
        return true;
    }
    return false;
}
// read_val snapshots the caller's serializable bindings; a token needing an
// omitted binding (handle, function, timed/error value, struct, collection) is refused.
bool UnitCompiler::read_val_with_environment(const Node& node, const natives::BuiltinSpec& spec, NodeId receiver,
                                             std::uint16_t dst, bool dynamic) {
    if (!builtin_arguments_ok(node, spec, receiver)) return false;
    const std::uint16_t mark = fb_->top();
    const std::uint16_t base = mark;
    if (!operand_window(base, 2)) return false;
    if (!window_value(receiver, base)) return false;
    const std::uint16_t env = static_cast<std::uint16_t>(base + 1);
    fb_->emit(OpCode::NewObject, env);
    std::vector<std::pair<std::string_view, Binding>> visible;
    scopes_.all(visible);
    std::unordered_map<std::string_view, Binding> names;
    for (const auto& entry : visible) names[entry.first] = entry.second;
    for (const auto& entry : session_bindings_) names.emplace(entry.first, entry.second);
    for (const auto& entry : top_level_bindings_) names.emplace(entry.first, entry.second);
    for (const auto& entry : global_bindings_) names.emplace(entry.first, entry.second);
    // A token cannot see an unbounded caller scope through read_val.
    if (names.size() > 4096) return fail(node, "limit:read-value-environment");
    std::vector<std::string_view> ordered;
    ordered.reserve(names.size());
    for (const auto& entry : names)
        if (entry.second.indexed_alias || entry.second.location_source) continue;
        else ordered.push_back(entry.first);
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
    fb_->set_offset(node.begin);
    const std::uint16_t window = 2 | (dynamic ? kDynamicDispatch : 0u);
    const std::size_t at = fb_->emit(OpCode::CallNative, base,
                                     static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(spec.id)), window);
    fb_->note(at, std::string(spec.name));
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    fb_->release_to(mark);
    return builder_ok();
}

bool UnitCompiler::stream_expression(const Node& node, std::uint16_t dst) {
    const bool insert = node.op == Op::StreamInsert;
    if (node.a == kNoNode || node.b == kNoNode) return fail(node, "statement:Command");
    if (kinds(node.a) != kKindStream) return fail(node, "statement:Command");
    const Binding* destination = nullptr;
    if (!insert) {
        const Node& target = ast_.at(node.b);
        if (target.kind != NodeKind::Ident) return fail(node, "extraction-destination");
        destination = find_binding(text(target));
        if (!destination || destination->invocation || destination->indexed_alias ||
            destination->location_source || destination->const_array || destination->const_scalar ||
            destination->readonly || destination->struct_id >= 0)
            return fail(node, "extraction-destination");
        const KindSet target_kinds = kinds(node.b);
        const KindSet scalar = kKindString | kKindNumber | kKindBool;
        if (target_kinds != 0 && !(target_kinds & kKindUnknown) && (target_kinds & ~scalar) != 0)
            return fail(node, "extraction-destination");
    }
    const std::uint16_t mark = fb_->top();
    if (insert) {
        const std::uint16_t base = mark;
        if (!operand_window(base, 2)) return false;
        if (!window_value(node.a, base)) return false;
        if (!window_value(node.b, static_cast<std::uint16_t>(base + 1))) return false;
        fb_->set_offset(node.begin);
        const std::size_t at = fb_->emit(OpCode::CallNative, base,
                                         static_cast<std::uint16_t>(kFirstBuiltin +
                                             static_cast<std::uint16_t>(natives::BuiltinId::StreamInsert)), 2);
        fb_->note(at, "<<");
        if (dst != base) fb_->emit(OpCode::Move, dst, base);
        fb_->release_to(mark);
        return builder_ok();
    }
    // The expression's value is the stream: keep it across the call.
    std::uint16_t keep = 0;
    if (!temp(keep)) return false;
    if (!window_value(node.a, keep)) return false;
    const std::uint16_t base = fb_->top();
    if (!operand_window(base, 2)) return false;
    fb_->emit(OpCode::Move, base, keep);
    if (!window_value(node.b, static_cast<std::uint16_t>(base + 1))) return false;
    fb_->set_offset(node.begin);
    const std::size_t at = fb_->emit(OpCode::CallNative, base,
                                     static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::StreamExtractValue)), 2);
    fb_->note(at, ">>");
    std::uint16_t untyped = 0;
    if (!fb_->constant(Value::integer(-1), untyped)) return builder_ok();
    if (!store_binding(*destination, base, untyped)) return false;
    if (dst != keep) fb_->emit(OpCode::Move, dst, keep);
    fb_->release_to(mark);
    return builder_ok();
}

bool UnitCompiler::command_or_stream_extraction(const Node& node) {
    // Both directions lower to a native over the parsed operands, evaluated
    // exactly once in legacy's order.
    if (node.a == kNoNode || node.b == kNoNode) return fail(node, "statement:Command");
    const bool insert = (node.flags & kFlagStreamInsert) != 0;
    if (kinds(node.a) != kKindStream) return fail(node, "statement:Command");

    const Binding* destination = nullptr;
    if (!insert) {
        const Node& target = ast_.at(node.b);
        if (target.kind != NodeKind::Ident) return fail(node, "statement:Command");
        destination = find_binding(text(target));
        if (!destination || destination->invocation || destination->indexed_alias ||
            destination->location_source || destination->const_array || destination->const_scalar ||
            destination->readonly || destination->struct_id >= 0)
            return fail(node, "statement:Command");
        const KindSet target_kinds = kinds(node.b);
        const KindSet scalar = kKindString | kKindNumber | kKindBool;
        if (target_kinds != 0 && !(target_kinds & kKindUnknown) && (target_kinds & ~scalar) != 0)
            return fail(node, "extraction-destination");
    }

    const std::uint16_t mark = fb_->top();
    const std::uint16_t base = mark;
    if (!operand_window(base, 2)) return false;
    if (!window_value(node.a, base)) return false;
    if (!window_value(node.b, static_cast<std::uint16_t>(base + 1))) return false;
    fb_->set_offset(node.begin);
    const auto id = insert ? natives::BuiltinId::StreamInsert : natives::BuiltinId::StreamExtractValue;
    const std::size_t at = fb_->emit(OpCode::CallNative, base,
                                     static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(id)), 2);
    fb_->note(at, insert ? "<<" : ">>");
    if (!insert) {
        std::uint16_t untyped = 0;
        if (!fb_->constant(Value::integer(-1), untyped)) return builder_ok();
        if (!store_binding(*destination, base, untyped)) return false;
    }
    fb_->release_to(mark);
    return builder_ok();
}
} // namespace nift::rt::detail
