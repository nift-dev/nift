#include "rt/compiler_struct_dispatch.h"
#include "rt/aggregate.h"
#include "rt/string.h"
#include "rt/natives/builtin.h"
#include "rt/native.h"

// rt-lint: cold-file R8 dynamic dispatch for ambiguous struct receivers.
namespace nift::rt::detail {

bool UnitCompiler::struct_dispatch_dynamic(NodeId receiver, bool is_this, int s) const {
    if (is_this || s < 0) return false;
    const std::string_view name = plan_.structs[static_cast<std::size_t>(s)].name;
    std::size_t declarations = 0;
    for (const StructInfo& info : plan_.structs)
        if (info.name == name) ++declarations;
    const bool session_versions = session_ && session_->struct_names.count(std::string(name)) != 0;
    if (declarations <= 1 && !session_versions) return false;
    if (receiver != kNoNode) {
        const Node& object = ast_.at(receiver);
        if (object.kind == NodeKind::Ident) {
            const Binding* binding = find_binding(text(object));
            if (binding != nullptr && binding->struct_static && binding->struct_id == s) return false;
        }
    }
    return true;
}

// An ordinary method call on an ambiguous receiver: look up the method in the
// runtime recipe of the instance's descriptor version, check its arity before
// any argument runs, then call it with the hidden receiver.
// A field read on an instance whose schema version is not statically known:
// the runtime field lookup is keyed by atom and the descriptor decides privacy.
// Legacy refuses field access in loop code (L42).
bool UnitCompiler::struct_member_dynamic(const Node& node, std::uint16_t dst) {
    if (field_in_loop_code()) return fail(node, "context:struct-field");
    const bool in_return = deferred_.return_statement != 0;
    const auto error_offset = [&] {
        return in_return ? deferred_.return_statement : site(node);
    };
    const std::uint16_t mark = fb_->top();
    std::uint16_t slot = 0;
    if (!temp(slot) || !expr_to(node.a, slot)) return false;
    const Atom key = atom(text(ast_.at(node.b)));
    if (key.id > 0xffff) return fail(node, "limit:atoms");
    fb_->set_offset(error_offset());
    const std::size_t at = fb_->note(fb_->emit(OpCode::FieldGetPublic, dst, slot,
                                               static_cast<std::uint16_t>(key.id)),
                                     std::string(text(ast_.at(node.b))));
    if (in_return) fb_->mark_return_prefix(at);
    fb_->release_to(mark > dst ? mark : static_cast<std::uint16_t>(dst + 1));
    return builder_ok();
}

bool UnitCompiler::struct_method_dynamic(const Node& node, [[maybe_unused]] int s, std::uint16_t dst) {
    const Node& callee = ast_.at(node.a);
    const std::string_view name = text(ast_.at(callee.b));
    if (!plain_postfix(node) || !plain_postfix(callee) || !no_trailing_comma(node)) return false;
    const bool in_return = (fb_->flags() & kInstrReturnCall) != 0;
    const auto error_offset = [&] {
        return in_return && deferred_.return_statement != 0 ? deferred_.return_statement : site(node);
    };
    // A private method is callable from another method of the same schema name;
    // the runtime opcode compares the caller schema name with the receiver's
    // descriptor, so a union receiver of another schema is still rejected.
    const bool own = current_struct() >= 0 && plan_.is_method(function_);
    const std::string caller_schema = own
        ? std::string(plan_.structs[static_cast<std::size_t>(current_struct())].name) : std::string();
    const std::uint16_t mark = fb_->top();
    std::uint16_t receiver_slot = 0;
    if (!temp(receiver_slot) || !expr_to(callee.a, receiver_slot)) return false;
    std::uint16_t name_key = 0;
    if (!fb_->constant(make_string(name), name_key)) return builder_ok();
    std::uint16_t callee_reg = 0;
    if (!temp(callee_reg)) return false;
    fb_->set_offset(error_offset());
    const std::size_t lookup = fb_->note(
        fb_->emit(caller_schema.empty() ? OpCode::StructMethodPublic : OpCode::StructMethodOwn,
                  callee_reg, receiver_slot, name_key),
        caller_schema.empty() ? std::string(name) : caller_schema);
    if (in_return) fb_->mark_return_prefix(lookup);
    const std::size_t found = fb_->emit(OpCode::JmpNotNull, callee_reg);

    // Null (no method in the instance's schema version): the ordinary missing
    // method error, before any argument runs. JmpNotNull skips this block.
    fb_->set_offset(error_offset());
    std::string missing = "struct has no method: " + std::string(name);
    if (in_return) missing = "return: " + missing;
    const std::size_t absent = fb_->note(fb_->emit(OpCode::Undefined, dst, 1), std::move(missing));
    fb_->mark_deferred_raise(absent);
    fb_->emit(OpCode::LoadNull, dst);
    const std::size_t done = fb_->emit(OpCode::Jmp);

    if (!fb_->patch(found, fb_->here())) return builder_ok();
    std::uint16_t argc_key = 0;
    if (!fb_->constant(Value::integer(node.count), argc_key)) return builder_ok();
    fb_->set_offset(error_offset());
    std::string arity = "struct method argument count mismatch";
    if (in_return) arity = "return: " + arity;
    const std::size_t arity_note = fb_->note(fb_->emit(OpCode::StructMethodArity, callee_reg, argc_key),
                                             std::move(arity));
    if (in_return) fb_->mark_return_prefix(arity_note);
    const std::uint16_t base = fb_->top();
    if (!operand_window(base, node.count + 1)) return false;
    fb_->emit(OpCode::Move, base, receiver_slot);
    const NodeId* args = ast_.list(node);
    for (std::uint32_t k = 0; k < node.count; ++k)
        if (!window_value(args[k], static_cast<std::uint16_t>(base + 1 + k))) return false;
    const bool numeric_return = session_ && (fb_->flags() & kInstrReturnCall);
    const std::size_t at = fb_->emit(OpCode::CallValue, base, callee_reg,
                                     static_cast<std::uint16_t>(node.count + 1));
    fb_->note(at, std::string(name), false, false, numeric_return);
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    fb_->release_to(mark);
    return builder_ok();
}

// Presentation names on an ambiguous receiver: the instance's own public
// zero-argument method wins; otherwise the built-in renders the receiver.
bool UnitCompiler::struct_presentation_dynamic(const Node& node, int s, std::uint16_t dst) {
    (void)s;
    const Node& callee = ast_.at(node.a);
    const std::string_view name = text(ast_.at(callee.b));
    if (node.count != 0 || !plain_postfix(node) || !plain_postfix(callee) || !no_trailing_comma(node))
        return false;
    const natives::BuiltinSpec* spec = natives::find_builtin(natives::Receiver::Any, name);
    if (spec == nullptr) return false;
    const bool in_return = (fb_->flags() & kInstrReturnCall) != 0;
    const auto error_offset = [&] {
        return in_return && deferred_.return_statement != 0 ? deferred_.return_statement : site(node);
    };
    const std::uint16_t mark = fb_->top();
    std::uint16_t receiver_slot = 0;
    if (!temp(receiver_slot) || !expr_to(callee.a, receiver_slot)) return false;
    std::uint16_t name_key = 0;
    if (!fb_->constant(make_string(name), name_key)) return builder_ok();
    std::uint16_t callee_reg = 0;
    if (!temp(callee_reg)) return false;
    fb_->set_offset(error_offset());
    fb_->note(fb_->emit(OpCode::StructMethodPresentation, callee_reg, receiver_slot, name_key),
              std::string(name));
    const std::size_t found = fb_->emit(OpCode::JmpNotNull, callee_reg);

    // No eligible method: the built-in presentation renders the receiver.
    const std::uint16_t base = fb_->top();
    if (!operand_window(base, 1)) return false;
    fb_->emit(OpCode::Move, base, receiver_slot);
    fb_->set_offset(error_offset());
    const std::size_t native = fb_->emit(
        OpCode::CallNative, base,
        static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(spec->id)), 1);
    fb_->note(native, std::string(spec->name));
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    const std::size_t done = fb_->emit(OpCode::Jmp);

    if (!fb_->patch(found, fb_->here())) return builder_ok();
    const std::uint16_t method_base = fb_->top();
    if (!operand_window(method_base, 1)) return false;
    fb_->emit(OpCode::Move, method_base, receiver_slot);
    fb_->set_offset(error_offset());
    const std::size_t called = fb_->emit(OpCode::CallValue, method_base, callee_reg, 1);
    fb_->note(called, std::string(name), false, false, session_ && (fb_->flags() & kInstrReturnCall));
    if (dst != method_base) fb_->emit(OpCode::Move, dst, method_base);
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    fb_->release_to(mark);
    return builder_ok();
}

} // namespace nift::rt::detail
