// B4 (docs/runtime-2/checkpoints/b4-dispatch.md): a built-in method call on a
// receiver whose kinds are a closed union of plain families (or of map, set
// and stack for their read-only natives) that bind_method does not bind. The
// admission table (rt/op_admission.h) decides; the call compiles to one
// flagged CallNative whose native the VM selects from the receiver's run-time
// family, or legacy's ordinary error for a family without that method.
#include "rt/compiler_dispatch.h"

#include "rt/alias.h"
#include "rt/atom.h"
#include "rt/builtin_bind.h"
#include "rt/compiler_call.h"
#include "rt/compiler_handles.h"
#include "rt/compiler_native_args.h"
#include "rt/legacy_names.h"
#include "rt/module_data.h"
#include "rt/module_link.h"
#include "rt/native.h"
#include "rt/op_admission.h"
#include "rt/prepared_parse.h"
#include "rt/source_scan.h"
#include "rt/vm_mutants.h"
#include "rt/vm_ops.h"

// rt-lint: cold-file compile-time admission of dynamic method dispatch

namespace nift::rt::detail {

// -1: not a Dynamic case (the caller keeps its refusal); 0: refused here (an
// argument rule); 1: compiled.
int UnitCompiler::dynamic_method_call(const Node& node, NodeId receiver, std::string_view name, std::uint16_t dst) {
    const MethodAdmission admitted = admit_dynamic_method(kinds(receiver), name, node.count);
    if (admitted.admission != Admission::Dynamic) return -1;
    // B5: a struct instance among the receiver kinds fails only if no struct
    // of the unit declares a method of that name (legacy would call it).
    // Legacy's text for a struct instance depends on the receiver's syntax: a
    // name gives "struct has no method: <name>", an element or member read the
    // tagged value's "unknown value or malformed expression" (probed, b5-refsem.md
    // section 8 B); the table has the second only, so a named struct receiver
    // keeps its refusal.
    if (kinds(receiver) & kKindStruct) {
        if (ast_.at(receiver).kind == NodeKind::Ident) return -1;
        for (const StructInfo& s : plan_.structs)
            if (s.method(name)) return -1;
    }
    for (const DispatchCandidate& branch : admitted.branches)
        if (branch.spec && !builtin_arguments_ok(node, *branch.spec, receiver)) return 0;
    // R1: a lazy get() lowers to a receiver-family check before the key or the
    // default is evaluated, so a failing (non-object) family has no argument
    // side effects even when the args are observable.
    const bool lazy_get = admitted.spec && admitted.spec->id == natives::BuiltinId::ObjGet && node.count == 2;
    if (admitted.fails() && !lazy_get) {
        // Legacy reports a family without the method before evaluating any
        // argument: arguments must be unobservable (W2/W4's rule), and a
        // malformed-expression report quotes the call's text on one line.
        const NodeId* args = ast_.list(node);
        for (std::uint32_t k = 0; k < node.count; ++k)
            if (!unobservable_argument(args[k])) return fail(node, "builtin-receiver:" + std::string(name)) ? 1 : 0;
        for (const DispatchCandidate& branch : admitted.branches)
            if (branch.failure == DispatchFailure::Malformed && text(node).find('\n') != std::string_view::npos)
                return fail(node, "builtin-receiver:" + std::string(name)) ? 1 : 0;
    }
#if defined(NIFT_B5_MUTANT) && NIFT_B5_MUTANT == 12
    // T2: the tagged sites lose the run-time kind check (compiled as static calls).
    const bool flagged = (kinds(receiver) & kKindTagged) == 0;
#else
    const bool flagged = true;
#endif
    return builtin_call(node, *admitted.spec, receiver, dst, flagged) ? 1 : 0;
}

// The immediately reached right-hand call reads the same local parameter
// that the built-in type test just checked. No intermediate code can rebind it.
int UnitCompiler::guarded_string_contains(const Node& node, std::uint16_t dst) {
    if (session_ || in_lambda_ || !in_function_ || plan_.coroutines ||
        !imported_module_data(plan_, node)) return -1;
    const auto& check = ast_.at(node.a);
    const auto& call = ast_.at(node.b);
    if (check.kind != NodeKind::Binary || check.op != Op::Eq || call.kind != NodeKind::Call || call.count != 1)
        return -1;
    const auto& test = ast_.at(check.a);
    const auto& label = ast_.at(check.b);
    const auto& method = ast_.at(call.a);
    if (test.kind != NodeKind::Call || test.count != 1 || label.kind != NodeKind::String ||
        text(label) != R"("string")" || method.kind != NodeKind::Member || text(ast_.at(method.b)) != "contains")
        return -1;
    const auto& type_name = ast_.at(test.a);
    if (type_name.kind != NodeKind::Ident || text(type_name) != "type" ||
        find_binding("type") || plan_.index.count("type") || plan_.struct_index.count("type")) return -1;
    const int s = current_struct();
    if (s >= 0 && plan_.structs[static_cast<std::size_t>(s)].method("type")) return -1;
    const auto tested = ast_.list(test)[0];
    const auto& receiver = ast_.at(method.a);
    const auto& input = ast_.at(tested);
    if (receiver.kind != NodeKind::Ident || input.kind != NodeKind::Ident || text(receiver) != text(input)) return -1;
    const auto* binding = find_binding(text(input));
    if (!binding || binding->cell || binding->decl_node == kNoNode ||
        ast_.at(binding->decl_node).kind != NodeKind::Param) return -1;
    const auto possible = kinds(method.a);
    if (!(possible & kKindString) || (possible & ~(kKindAll | kKindTagged))) return -1;
    if (!plain_postfix(call) || !plain_postfix(method) || !no_trailing_comma(call)) return 0;
    const auto& spec = natives::builtin_spec(natives::BuiltinId::StrContains);
    return builtin_call(call, spec, method.a, dst) ? 1 : 0;
}

bool UnitCompiler::length_call(const Node& node, NodeId receiver_node, bool size, std::uint16_t dst) {
    // A direct stream read can return null at EOF. As a script print
    // operand the length operator can use its own error position. Other
    // contexts can require statement or function-frame attribution.
    bool stream_line_length = false;
    const Node& length_receiver = ast_.at(receiver_node);
    if (!size && print_arg_ == &node && !in_function_ && !session_ && !(fb_->flags() & kInstrReturnCall) &&
        kinds(receiver_node) == (kKindString | kKindNull) && length_receiver.kind == NodeKind::Call) {
        const Node& read = ast_.at(length_receiver.a);
        if (read.kind == NodeKind::Member) {
            const natives::BuiltinSpec* spec = nullptr;
            stream_line_length = bind_method(kinds(read.a), text(ast_.at(read.b)), spec) == MethodBinding::Bound &&
                                 spec->id == natives::BuiltinId::StreamReadLine;
        }
    }
    // An unproven receiver is checked at run time (legacy's reached error or
    // the container length); a proved non-container kind keeps the refusal.
    const KindSet length_kinds = kinds(receiver_node);
    const bool package_length = plan_.linked && plan_.linked->locate(node.begin).module > 0;
    const Binding* local_length = ast_.at(receiver_node).kind == NodeKind::Ident
                                      ? find_binding(text(ast_.at(receiver_node))) : nullptr;
    const bool local_value_length = local_length && !local_length->global && !local_length->cell &&
        local_length->decl_node != kNoNode && ast_.at(local_length->decl_node).kind == NodeKind::Ident;
    const NodeKind length_receiver_kind = ast_.at(receiver_node).kind;
    const bool non_ident_length = length_receiver_kind == NodeKind::Call ||
        length_receiver_kind == NodeKind::Member || length_receiver_kind == NodeKind::Index;
    const bool unproved_length = length_kinds == 0 || (length_kinds & (kKindUnknown | kKindNull)) != 0;
    const bool imprecise_length = is_imprecise(length_kinds) && !(length_kinds & kKindUnknown);
    const bool dynamic_length = package_length || imprecise_length || safe_chain(receiver_node) ||
        ((local_value_length || non_ident_length) && unproved_length);
    if (!stream_line_length && length_kinds != kKindBytes && !dynamic_length &&
        !kinds_within(receiver_node, size ? kKindAggregate : static_cast<KindSet>(kKindAggregate | kKindString), node,
                      "type:length"))
        return false;
    // Legacy's prepared `length()` counts an object's members; the canonical
    // one rejects an object (D-018).
    if (!size && (kinds(receiver_node) & kKindObject) && loop_type_error_ambiguous())
        return fail(node, "context:object-length");
    const std::uint16_t mark = fb_->top();
    std::uint16_t receiver = 0;
    if (!reg_any(receiver_node, receiver)) return false;
    const bool return_error = return_error_attribution();
    fb_->set_offset(return_error && deferred_.return_statement != 0 ? deferred_.return_statement : site(node));
    const auto mode = stream_line_length ? LengthMode::StreamLine : size ? LengthMode::Size : LengthMode::Length;
    const auto saved_flags = fb_->flags();
    if (return_error) fb_->set_flags(static_cast<std::uint8_t>(saved_flags | kInstrReturnError));
    const std::size_t at = fb_->emit(OpCode::Length, dst, receiver, static_cast<std::uint16_t>(mode));
    fb_->set_flags(saved_flags);
    fb_->note(at, std::string(text(node)));
    fb_->release_to(mark);
    return true;
}

bool UnitCompiler::index(const Node& node, std::uint16_t dst) {
    if (!plain_postfix(node)) return false;
    std::string location;
    if (!argument_path(node, location)) return false;
    if (index_depth_ > 0) return fail(node, "path-in-index");
    const KindSet object_kinds = kinds(node.a), key_kinds = kinds(node.b);
    const bool array = (object_kinds & ~kKindArray) == 0;
    const bool bytes = object_kinds == kKindBytes && key_kinds && !(key_kinds & ~kKindNumber) &&
        (!loop_reachable() || (loop_region() && key_kinds == kKindInt && ast_.at(node.a).kind == NodeKind::Ident &&
                              ast_.at(node.b).kind == NodeKind::Ident));
    const bool object = (object_kinds & ~kKindObject) == 0 && (key_kinds & ~kKindString) == 0;
    const Node& key_ast = ast_.at(node.b);
    // A loop print argument is re-parsed textually; it rejects object length().
    const bool print_index = call_arg_span_ && node.begin >= call_arg_span_->begin && node.end <= call_arg_span_->end;
    if (print_index && ast_.at(node.a).kind == NodeKind::Ident && loop_region() &&
        key_ast.kind == NodeKind::Call && key_ast.count == 0) {
        const Node& callee = ast_.at(key_ast.a);
        if (callee.kind == NodeKind::Member &&
            text(ast_.at(callee.b)) == "length" &&  // rt-lint: allow-string-compare compile time
            ast_.at(callee.a).kind == NodeKind::Ident && kinds(callee.a) == kKindObject) {
            const bool ok = legacy_fatal(node, "unknown value or malformed expression: " +
                                               std::string(text(key_ast)), dst);
            return ok;
        }
    }
    const bool bad_bytes_key = object_kinds == kKindBytes && key_kinds == kKindString &&
        !loop_reachable() && !session_ && key_ast.kind == NodeKind::Ident;
    const bool bad_boolean_key = in_lambda_ && !session_ && !loop_reachable() &&
                                 return_read_offset_ == kNoNode && object_kinds == kKindArray &&
                                 (key_ast.kind == NodeKind::True || key_ast.kind == NodeKind::False);
    const Node& receiver = ast_.at(node.a);
    const Binding* parameter = in_lambda_ && receiver.kind == NodeKind::Ident ? find_binding(text(receiver)) : nullptr;
    const bool null_parameter = parameter && parameter->decl_node != kNoNode &&
        ast_.at(parameter->decl_node).kind == NodeKind::Param && !session_ && !loop_reachable() &&
        return_read_offset_ == kNoNode && object_kinds == kKindNull && key_ast.kind == NodeKind::Number;
    const Node* null_call = null_parameter && (!module_names_ || module_names_->empty())
        ? direct_null_index_call(ast_, root_, node_id(node)) : nullptr;
    const bool null_script_index = object_kinds == kKindNull && receiver.kind == NodeKind::Ident && !session_ &&
        key_ast.kind == NodeKind::String && !key_ast.count && key_ast.a == kNoNode && print_arg_ == &node &&
        !in_function_ && !loop_reachable() && !plan_.coroutines && (!module_names_ || module_names_->empty());
    const Binding* local_index = receiver.kind == NodeKind::Ident ? find_binding(text(receiver)) : nullptr;
    const bool local_value_index = local_index && !local_index->global && !local_index->cell &&
        local_index->decl_node != kNoNode && ast_.at(local_index->decl_node).kind == NodeKind::Ident;
    const NodeKind index_receiver_kind = ast_.at(node.a).kind;
    const bool non_ident_index = index_receiver_kind == NodeKind::Call ||
        index_receiver_kind == NodeKind::Member || index_receiver_kind == NodeKind::Index ||
        index_receiver_kind == NodeKind::SafeMember || index_receiver_kind == NodeKind::SafeIndex;
    const bool unproved_index = object_kinds == 0 || (object_kinds & (kKindUnknown | kKindNull)) != 0;
    const bool grouped_null_index = grouped_receiver_root(node) && object_kinds == kKindNull;
    const bool dynamic_index = node.kind == NodeKind::SafeIndex || grouped_null_index || safe_chain(node.a) ||
        (plan_.linked && plan_.linked->locate(node.begin).module > 0) ||
        ((local_value_index || non_ident_index) && unproved_index) ||
        (is_imprecise(object_kinds | key_kinds) && !((object_kinds | key_kinds) & kKindUnknown));
    // A known-null receiver has no location to index: legacy's reached error is
    // admitted only for the literal-string print form above. Anything with an
    // effectful key must refuse before running (v49 selector parity).
    if (object_kinds == kKindNull && node.kind != NodeKind::SafeIndex && !null_script_index && !null_call)
        return fail(node, "type:index");
    if (!dynamic_index && !(array && !(key_kinds & ~kKindNumber)) && !bytes && !object && !bad_boolean_key &&
        !bad_bytes_key && !null_call && !null_script_index && !unknown_defers(object_kinds | key_kinds))
        return fail(node, "type:index");
    const std::uint16_t mark = fb_->top();
    std::uint16_t object_reg = 0, key = 0;
    const Node& chain = chain_enter(node);
    const std::string_view saved_note = global_note_;
    const bool note_set = global_note_.empty() && ast_.at(node.a).kind != NodeKind::Array;
    const bool offset_set = global_offset_set_;
    if (ast_.at(node.a).kind == NodeKind::Array) { global_offset_set_ = true; global_offset_ = node.begin; }
    if (note_set) global_note_ = text(node);
    const bool receiver_ok = reg_any(node.a, object_reg);
    if (note_set) global_note_ = saved_note;
    global_offset_set_ = offset_set;
    chain_next_ = nullptr;
    if (!receiver_ok || !retain_receiver(object_reg, object_reg < mark, node.b)) return false;  // H-A: b[g()]
    // R7: `?[` short-circuits only a null receiver; the key is not evaluated
    // then, and every non-null receiver takes the ordinary index read.
    const bool safe = node.kind == NodeKind::SafeIndex;
    std::size_t safe_done = 0;
    if (safe) {
        const std::size_t not_null = fb_->emit(OpCode::JmpNotNull, object_reg);
        if (safe_short(dst, safe_done)) safe_done = 0;
        if (!fb_->patch(not_null, fb_->here())) return builder_ok();
    }
    ++index_depth_;
    const std::uint8_t saved_flags = fb_->flags();
    fb_->set_flags(static_cast<std::uint8_t>(saved_flags | kInstrIndexKey));
    const bool key_ok = expr_any(node.b, key);
    fb_->set_flags(saved_flags);
    --index_depth_;
    if (!key_ok) return false;
    if (null_call || null_script_index) {
        const bool ok = legacy_fatal(null_call ? *null_call : node, "invalid index", dst);
        fb_->release_to(mark);
        return ok;
    }
    if (bad_boolean_key || bad_bytes_key) {
        const std::string kind = bad_bytes_key ? "bytes" : "JSON array";
        const bool ok = legacy_fatal(node, kind + " indices must be non-negative integers in '" +
                                     std::string(location.empty() ? text(chain) : location) + "'", dst);
        fb_->release_to(mark);
        return ok;
    }
    fb_->set_offset(site(node));
    const std::size_t at = fb_->emit(OpCode::GetIndex, dst, object_reg, key);
    const std::size_t note_index = fb_->note(at, location.empty() ? std::string(text(chain)) : std::move(location));
    if (print_index && loop_region() && ast_.at(node.a).kind == NodeKind::Ident &&
        !(kinds(node.a) & kKindBytes))
        fb_->mark_textual_index(note_index);
    if (safe && safe_done && !fb_->patch(safe_done, fb_->here())) return builder_ok();
    fb_->release_to(mark);
    return true;
}
} // namespace nift::rt::detail
