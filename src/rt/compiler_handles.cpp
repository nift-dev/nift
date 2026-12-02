#include "rt/compiler_handles.h"
#include <algorithm>

#include "rt/builtin_bind.h"
#include "rt/atom.h"

#include <unordered_set>

#include <string>
#include <vector>


// CP17 W13: handle values are a forgery barrier. A handle may appear only as
// a local binding's value, a method receiver with a native bound for that
// handle family, or the argument of the free close(handle). Everything else
// (aggregates, calls, returns, captures, comparison, rendering, interpolation)
// is refused before execution with the same reason for every shape.
namespace nift::rt::detail {

namespace {

// Lexical function ownership: main is 0; every FnDecl/Lambda is its own
// function. Only names declared in the current function are local. A handle
// read in a nested function whose binding lives in an enclosing function is a
// capture, even when the immediate use is a permitted receiver/close.
struct FunctionOwner {
    NodeId parent = kNoNode;  // index, not node id
    std::unordered_set<std::string_view> decls;
};

std::size_t owner_index(NodeId fn_node) { return static_cast<std::size_t>(fn_node) + 1u; }

void collect_function_owners(const Ast& ast, NodeId id, std::size_t owner, std::vector<FunctionOwner>& owners,
                             std::vector<std::size_t>& node_owner) {
    if (id == kNoNode || id >= ast.size()) return;
    node_owner[id] = owner;
    const Node& n = ast.at(id);
    if (n.kind == NodeKind::FnDecl || n.kind == NodeKind::Lambda) {
        const std::size_t inner = owner_index(id);
        owners[inner].parent = owner;
        const NodeId* params = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) {
            const NodeId param = params[k];
            node_owner[param] = inner;
            owners[inner].decls.insert(ast.text(ast.at(param)));
        }
        collect_function_owners(ast, n.b, inner, owners, node_owner);
        return;
    }
    if (n.kind == NodeKind::Declare && n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident)
        owners[owner].decls.insert(ast.text(ast.at(n.a)));
    if (n.kind == NodeKind::For) {
        const NodeId* names = ast.list(ast.at(n.a));
        for (std::uint32_t k = 0; k < ast.at(n.a).count; ++k)
            owners[owner].decls.insert(ast.text(ast.at(names[k])));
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


// Legacy file/stream write uses a literal argument's raw text (interpolation
// is not applied to that spelling), unlike an evaluated value.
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

// A managed handle inside a `thread(...)` argument is admitted at compile time
// so the isolate transfer can refuse it with the specific non-transferable
// resource error at the spawn site (CP23). Ordinary calls keep the CP17
// handle-flow barrier.
bool inside_thread_argument(const Ast& ast, NodeId id, const std::vector<NodeId>& parent) {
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
        const NodeId* args = ast.list(pn);
        for (std::uint32_t k = 0; k < pn.count; ++k)
            if (args[k] == current) return true;
        return false;
    }
    return false;
}

bool handle_position_allowed(const Ast& ast, NodeId id, const std::vector<NodeId>& parent,
                             const UnitKinds& kinds) {
    const NodeId p = id < parent.size() ? parent[id] : kNoNode;
    if (p == kNoNode) return false;
    const Node& pn = ast.at(p);
    // The parsed operands of a stream insertion/extraction statement or
    // expression.
    if (pn.kind == NodeKind::Command && (pn.a == id || pn.b == id)) return true;
    if (pn.kind == NodeKind::Binary && (pn.op == Op::StreamInsert || pn.op == Op::StreamExtract) &&
        (pn.a == id || pn.b == id)) return true;
    // A local binding: `x := handle` / `x = handle` (and the target identifier
    // itself, whose inferred kinds include the handle kind).
    if ((pn.kind == NodeKind::Declare || pn.kind == NodeKind::Assign) && ast.at(pn.a).kind == NodeKind::Ident)
        return pn.a == id || pn.b == id;
    if (pn.kind == NodeKind::Member && pn.a == id) {
        const NodeId call = p < parent.size() ? parent[p] : kNoNode;
        if (call == kNoNode) return false;
        const Node& cn = ast.at(call);
        if (cn.kind != NodeKind::Call || cn.a != p) return false;
        const natives::BuiltinSpec* spec = nullptr;
        const auto method = ast.text(ast.at(pn.b));
        if (bind_method(kinds.of(id), method, spec) == MethodBinding::Bound) return true;
        // A handle whose inferred type also carries null/other bits still
        // rejects every non-handle use; the native checks the reached handle.
        const KindSet handle = kinds.of(id);
        if ((handle & kKindStream) &&
            natives::find_builtin(natives::Receiver::Stream, method)) return true;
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
    }
    return false;
}

} // namespace

NodeId write_literal_argument(const Ast& ast, const Node& call, const natives::BuiltinSpec& spec) {
    if (spec.id != natives::BuiltinId::FileWrite && spec.id != natives::BuiltinId::FileWriteLine &&
        spec.id != natives::BuiltinId::FileWriteVal && spec.id != natives::BuiltinId::StreamWriteVal &&
        spec.id != natives::BuiltinId::StreamWrite &&
        spec.id != natives::BuiltinId::StreamWriteLine &&
        spec.id != natives::BuiltinId::FileAppend &&
        spec.id != natives::BuiltinId::FilePrepend &&
        spec.id != natives::BuiltinId::FileInsert &&
        spec.id != natives::BuiltinId::FileInsertBefore &&
        spec.id != natives::BuiltinId::FileInsertAfter && spec.id != natives::BuiltinId::FileReplace &&
        spec.id != natives::BuiltinId::FileReplaceOnce)
        return kNoNode;
    const NodeId* args = ast.list(call);
    for (std::uint32_t k = 0; k < call.count; ++k)
        if (contains_interpolated_literal(ast, args[k])) return args[k];
    return kNoNode;
}

bool check_handle_flow(const Ast& ast, NodeId root, const UnitKinds& kinds, std::string& reason,
                       std::uint32_t& offset, const SessionCompileContext* session) {
    // The validation loop below only examines nodes with a handle kind. Avoid
    // building ownership/parent graphs when none of its cases can apply.
    bool has_handles = false;
    for (NodeId id = 0; id < ast.size(); ++id) has_handles = has_handles || (kinds.of(id) & kKindHandle);
    if (!has_handles) return false;
    std::vector<FunctionOwner> owners(ast.size() + 1u);
    std::vector<std::size_t> node_owner(ast.size(), 0);
    collect_function_owners(ast, root, 0, owners, node_owner);
#if !defined(NIFT_SESSION_RESOURCE_MUTANT) || NIFT_SESSION_RESOURCE_MUTANT != 5
    if (session) for (const auto& symbol : session->symbols) owners[0].decls.insert(symbol.name);
#else
    (void)session;
#endif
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
        if (handle_read_crosses_function(ast, id, node_owner, owners)) {
            reason = "host-handle-flow";
            offset = ast.at(id).begin;
            return true;
        }
        if (inside_thread_argument(ast, id, parent)) {
            reason = "non-transferable resource: cannot transfer a managed file/stream/process handle between isolates";
            offset = ast.at(id).begin;
            return true;
        }
        if (handle_position_allowed(ast, id, parent, kinds)) continue;
        reason = "host-handle-flow";
        offset = ast.at(id).begin;
        return true;
    }
    return false;
}

// read_val evaluates its token against the caller's visible bindings. The VM
// has no run-time name table, so at the call site we snapshot the bindings into
// an object and pass it to the native, which turns each serializable entry into
// a declaration in the token's evaluation unit. A binding whose value cannot
// be written as a Nift literal (handle, function, timed/error value, struct or
// collection) is omitted; a token that needs it is refused rather than read
// against a wrong value.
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
    // Bound the snapshot itself; a token cannot see an unbounded caller scope
    // through read_val.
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
    // The extraction native returns the new destination value, but the
    // expression's value is the stream. Keep the stream in its own register
    // across the call (and the destination write-back).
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
    // Both directions lower to a compiler-internal native over the parsed
    // operands: `stream << value` evaluates the stream then the value and
    // writes with normal write rendering; `stream >> target` evaluates the
    // stream then reads the target's current value, extracts once and rebinds
    // it. Everything is evaluated exactly once, in legacy's order.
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
