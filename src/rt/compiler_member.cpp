#include "rt/compiler_member.h"

#include "rt/atom.h"
#include "rt/module_link.h"

// R7 dynamic member reads and their reached diagnostics (split from
// compiler_call.cpp to keep the admission concern readable).

namespace nift::rt::detail {

bool UnitCompiler::member(const Node& node, std::uint16_t dst) {
    bool is_this = false;  // CP12b: a struct field
    if (const int s = struct_of_receiver(node.a, is_this); s >= 0) {
        if (grouped_receiver_root(node)) return fail(node, "struct-value");
        if (struct_dispatch_dynamic(node.a, is_this, s)) return struct_member_dynamic(node, dst);
        return struct_member(node, s, is_this, dst);
    }
    if (!plain_postfix(node)) return false;
    // R8: a proven instance whose schema version is not statically known reads
    // the field through the instance's descriptor (FieldGet is keyed by atom).
    if (node.kind == NodeKind::Member && ast_.at(node.a).kind == NodeKind::Ident) {
        const KindSet receiver_kinds = kinds(node.a);
        if ((receiver_kinds & kKindStruct) != 0 && (receiver_kinds & ~kKindStruct) == 0)
            return struct_member_dynamic(node, dst);
    }
    std::string location;
    if (!argument_path(node, location)) return false;
    if (error_member_access(node, dst, node.a)) return true;
    const Node& receiver = ast_.at(node.a);
    const Binding* parameter = in_lambda_ && receiver.kind == NodeKind::Ident ? find_binding(text(receiver)) : nullptr;
    const bool scalar_parameter_without_members = !session_ && return_read_offset_ == kNoNode &&
        parameter && parameter->decl_node != kNoNode &&
        ast_.at(parameter->decl_node).kind == NodeKind::Param && kinds(node.a) != 0 &&
        ((kinds(node.a) & ~kKindNumber) == 0 || kinds(node.a) == kKindNull);
    const bool null_script_member = print_arg_ == &node && kinds(node.a) == kKindNull &&
        receiver.kind == NodeKind::Ident && !in_function_ && !loop_reachable() && !session_ &&
        !plan_.coroutines && (!module_names_ || module_names_->empty());
    if (node.kind != NodeKind::SafeMember && (scalar_parameter_without_members || null_script_member))
        return expr_to(node.a, dst) &&
               legacy_fatal(node, "value has no member: " + std::string(text(ast_.at(node.b))), dst);
    // A receiver whose kind the compiler cannot prove (or has no proof for)
    // is checked at run time: legacy's missing-member error is reached.
    const KindSet member_kinds = kinds(node.a);
    // A lambda's `this` is resolved through the method receiver; a dynamic
    // read there is still refused (the lambda body may not capture it).
    const bool lambda_this = in_lambda_ && ast_.at(node.a).kind == NodeKind::Ident &&
                             text(ast_.at(node.a)) == "this";  // rt-lint: allow-string-compare compile time
    const bool grouped_null_member = grouped_receiver_root(node) && member_kinds == kKindNull;
    const bool dynamic_member = !lambda_this &&
        (node.kind == NodeKind::SafeMember || grouped_null_member || safe_chain(node.a) || member_kinds == 0 ||
         is_imprecise(member_kinds) || (member_kinds & (kKindUnknown | kKindObject)) != 0);
    if (!dynamic_member && !kinds_within(node.a, kKindObject, node, "type:member")) return false;
    const std::uint16_t mark = fb_->top();
    std::uint16_t object = 0;
    const Node& chain = chain_enter(node);
    const std::string_view saved_note = global_note_;
    const bool note_set = global_note_.empty() && ast_.at(node.a).kind != NodeKind::Array;
    if (note_set) global_note_ = text(node);
    const bool receiver_ok = reg_any(node.a, object);
    if (note_set) global_note_ = saved_note;
    chain_next_ = nullptr;
    if (!receiver_ok) return false;
    const NodeKind r = ast_.at(node.a).kind;  // CP12b: a call result or literal: textual wording (L43)
    const bool value_receiver = r != NodeKind::Ident && r != NodeKind::Member && r != NodeKind::Index;
    if (location.empty() && (value_receiver || receiver_text_wording(node, chain)))
        location = std::string(text(ast_.at(node.a)));
    const Atom key = atom(text(ast_.at(node.b)));
    if (key.id > 0xffff) return fail(node, "limit:atoms");
    // R7: `?.` short-circuits only a null receiver; every other receiver takes
    // the ordinary member read (and its reached error). The receiver was
    // evaluated exactly once above.
    const bool safe = node.kind == NodeKind::SafeMember;
    std::size_t safe_done = 0;
    if (safe) {
        const std::size_t not_null = fb_->emit(OpCode::JmpNotNull, object);
        if (safe_short(dst, safe_done)) safe_done = 0;
        if (!fb_->patch(not_null, fb_->here())) return builder_ok();
    }
    const bool return_error = return_error_attribution();
    fb_->set_offset(return_error && deferred_.return_statement != 0 ? deferred_.return_statement : site(node));
    const auto saved_flags = fb_->flags();
    if (return_error) fb_->set_flags(static_cast<std::uint8_t>(saved_flags | kInstrReturnError));
    const std::size_t at = fb_->emit(OpCode::GetMember, dst, object, static_cast<std::uint16_t>(key.id));
    fb_->set_flags(saved_flags);
    if (!location.empty()) fb_->note(at, std::move(location));
    if (safe && safe_done && !fb_->patch(safe_done, fb_->here())) return builder_ok();
    fb_->release_to(mark);
    return true;
}
} // namespace nift::rt::detail
