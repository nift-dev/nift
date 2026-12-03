#include "rt/compiler_native_contract.h"

#include "rt/native.h"
#include "rt/natives/builtin.h"
#include "rt/string.h"

#include <string>

namespace nift::rt::detail {

// CP14: a call of a built-in over a fresh window (receiver, arguments), D-018.
bool UnitCompiler::native_arg_check(std::uint16_t value, std::uint16_t receiver, bool has_receiver,
                                    natives::BuiltinId id, std::int32_t index, const Node& at) {
    const std::uint16_t mark = fb_->top();
    const std::uint16_t base = mark;
    if (!operand_window(base, 4)) return false;
    if (has_receiver) fb_->emit(OpCode::Move, base, receiver);
    else fb_->emit(OpCode::LoadNull, base);
    fb_->emit(OpCode::Move, static_cast<std::uint16_t>(base + 1), value);
    fb_->emit(OpCode::LoadI, static_cast<std::uint16_t>(base + 2),
              static_cast<std::uint16_t>(static_cast<std::uint16_t>(id)));
    fb_->emit(OpCode::LoadI, static_cast<std::uint16_t>(base + 3),
              static_cast<std::uint16_t>(static_cast<std::int16_t>(index)));
    fb_->set_offset(site(at));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin +
                                         static_cast<std::uint16_t>(natives::BuiltinId::NativeArgCheck)),
              4);
    fb_->release_to(mark);
    return builder_ok();
}

// R1 sequential contract: evaluate the receiver (once), then each argument,
// validating it before the next argument's evaluation; finally run the native.
bool UnitCompiler::sequential_builtin_call(const Node& node, const natives::BuiltinSpec& spec, NodeId receiver,
                                           std::uint16_t dst, bool dynamic) {
    const NodeId* args = ast_.list(node);
    const std::uint32_t window = node.count + (receiver != kNoNode ? 1u : 0u);
    if (window > 0x7fff) return fail(node, "limit:arguments");
    const std::uint16_t mark = fb_->top();
    const std::uint16_t base = mark;
    if (!operand_window(base, window)) return false;
    std::uint16_t receiver_reg = 0;
    std::uint32_t arg_base = 0;
    std::size_t to_failure = 0;
    bool have_failure = false;
    if (receiver != kNoNode) {
        receiver_reg = base;
        arg_base = 1;
        if (!window_value(receiver, receiver_reg)) return false;
        if (dynamic) {
            // A flagged site may meet another family (including a legacy tagged
            // family that shares the string tag): check the run-time receiver
            // family before any argument, then report the dispatch failure with
            // no argument side effects.
            const std::uint16_t check_mark = fb_->top();
            if (!operand_window(check_mark, 2)) return false;
            fb_->emit(OpCode::Move, check_mark, base);
            fb_->emit(OpCode::LoadI, static_cast<std::uint16_t>(check_mark + 1),
                      static_cast<std::uint16_t>(spec.receiver));
            fb_->set_offset(site(node));
            fb_->emit(OpCode::CallNative, check_mark,
                      static_cast<std::uint16_t>(kFirstBuiltin +
                                                 static_cast<std::uint16_t>(natives::BuiltinId::NativeFamilyCheck)),
                      2);
            to_failure = fb_->emit(OpCode::JmpFalse, check_mark);
            have_failure = true;
            fb_->release_to(check_mark);
        }
        if (!native_arg_check(receiver_reg, receiver_reg, true, spec.id, -1, node)) return false;
    }
    for (std::uint32_t k = 0; k < node.count; ++k) {
        const NodeId arg = args[k];
        if (ast_.at(arg).kind == NodeKind::Spread) return fail(ast_.at(arg), "spread");
        const std::uint16_t slot = static_cast<std::uint16_t>(base + arg_base + k);
        if (!window_value(arg, slot)) return false;
        if (!native_arg_check(slot, receiver_reg, receiver != kNoNode, spec.id, static_cast<std::int32_t>(k), node))
            return false;
    }
    fb_->set_offset(site(node));
    fb_->emit(OpCode::CallNative, base,
              static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(spec.id)),
              static_cast<std::uint16_t>(window));
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    std::size_t end = 0;
    if (have_failure) {
        end = fb_->emit(OpCode::Jmp);
        fb_->patch(to_failure, fb_->here());
        fb_->set_offset(site(node));
        const std::size_t at = fb_->emit(OpCode::CallNative, base,
                                         static_cast<std::uint16_t>(kFirstBuiltin +
                                             static_cast<std::uint16_t>(spec.id)),
                                         static_cast<std::uint16_t>(1u | kDynamicDispatch));
        fb_->note(at, std::string(text(node)));
        fb_->patch(end, fb_->here());
    }
    fb_->release_to(mark);
    return builder_ok();
}

// R1 lazy contract: obj.get(key) evaluates the receiver and key once. The
// default is evaluated only when the key is absent (present-null is present).
// A Dynamic receiver is checked before the key or default is evaluated, so a
// non-object receiver still reports the dispatch error without argument
// side effects.
bool UnitCompiler::lazy_get_call(const Node& node, const natives::BuiltinSpec& spec, NodeId receiver,
                                 std::uint16_t dst, bool dynamic) {
    const NodeId* args = ast_.list(node);
    const std::uint16_t mark = fb_->top();
    const std::uint16_t base = mark;
    if (!operand_window(base, 2)) return false;
    if (!window_value(receiver, base)) return false;
    std::size_t to_failure = 0;
    bool have_failure = false;
    if (dynamic) {
        const std::uint16_t tag_mark = fb_->top();
        if (!operand_window(tag_mark, 2)) return false;
        const std::uint16_t tag = tag_mark, six = static_cast<std::uint16_t>(tag_mark + 1);
        std::uint16_t untyped = 0;
        if (!fb_->constant(Value::integer(-1), untyped)) return false;
        fb_->set_offset(site(node));
        fb_->emit(OpCode::BindType, tag, base, untyped);
        fb_->keep_type(tag);  // consumed by the branch, not an ordinary binding check
        fb_->emit(OpCode::LoadI, six, 6);  // json object tag (vm_ops.h binding_tag)
        to_failure = fb_->emit(OpCode::JmpNotEq, tag, six);
        have_failure = true;
        fb_->release_to(tag_mark);
    }
    if (ast_.at(args[0]).kind == NodeKind::Spread) return fail(ast_.at(args[0]), "spread");
    if (ast_.at(args[1]).kind == NodeKind::Spread) return fail(ast_.at(args[1]), "spread");
    if (!window_value(args[0], static_cast<std::uint16_t>(base + 1))) return false;
    if (!native_arg_check(static_cast<std::uint16_t>(base + 1), base, true, spec.id, 0, node))
        return false;
    std::vector<std::size_t> ends;
    {
        const std::uint16_t has_mark = fb_->top();
        if (!operand_window(has_mark, 2)) return false;
        fb_->emit(OpCode::Move, has_mark, base);
        fb_->emit(OpCode::Move, static_cast<std::uint16_t>(has_mark + 1), static_cast<std::uint16_t>(base + 1));
        fb_->set_offset(site(node));
        fb_->emit(OpCode::CallNative, has_mark,
                  static_cast<std::uint16_t>(kFirstBuiltin +
                                             static_cast<std::uint16_t>(natives::BuiltinId::ObjHas)),
                  2);
        const std::size_t to_absent = fb_->emit(OpCode::JmpFalse, has_mark);
        fb_->set_offset(site(node));
        fb_->emit(OpCode::CallNative, base,
                  static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(spec.id)), 2);
        if (dst != base) fb_->emit(OpCode::Move, dst, base);
        ends.push_back(fb_->emit(OpCode::Jmp));
        fb_->patch(to_absent, fb_->here());
        fb_->release_to(has_mark);
    }
    if (!expr_to(args[1], dst)) return false;
    if (have_failure) ends.push_back(fb_->emit(OpCode::Jmp));
    if (have_failure) {
        fb_->patch(to_failure, fb_->here());
        fb_->set_offset(site(node));
        const std::size_t at = fb_->emit(
            OpCode::CallNative, base,
            static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(spec.id)),
            static_cast<std::uint16_t>(1u | kDynamicDispatch));
        fb_->note(at, std::string(text(node)));
    }
    for (const std::size_t jump : ends) fb_->patch(jump, fb_->here());
    fb_->release_to(mark);
    return builder_ok();
}

// R1 staged-path contract: each path operand is evaluated, resolved and
// glob-expanded (with the host authority limits) before the next operand, and
// the operation runs only after all operands are staged.
bool UnitCompiler::staged_paths_call(const Node& node, const natives::BuiltinSpec& spec, std::uint16_t dst) {
    using natives::BuiltinId;
    const NodeId* args = ast_.list(node);
    const std::uint8_t operation = natives::staged_path_operation(spec.id);
    const bool has_destination = operation == 1 || operation == 2;
    const std::uint32_t source_count = has_destination ? node.count - 1 : node.count;
    const std::uint16_t mark = fb_->top();
    std::uint16_t stage = 0;
    if (!temp(stage)) return false;
    fb_->emit(OpCode::NewArray, stage, 0, 0);

    const auto stage_operand = [&](NodeId value, std::uint16_t target, std::uint32_t flags) -> bool {
        std::uint16_t value_slot = 0, flag_slot = 0;
        if (!temp(value_slot) || !temp(flag_slot)) return false;
        if (value_slot != target + 1 || flag_slot != target + 2) return false;
        if (!window_value(value, value_slot)) return false;
        fb_->emit(OpCode::LoadI, flag_slot, static_cast<std::uint16_t>(flags));
        fb_->set_offset(site(ast_.at(value)));
        const std::size_t at = fb_->emit(
            OpCode::CallNative, target,
            static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(BuiltinId::PathStageAdd)), 3);
        fb_->note(at, std::string(spec.name));  // the source operation for host-order/coro reasons
        fb_->release_to(static_cast<std::uint16_t>(target + 1));
        return builder_ok();
    };

    for (std::uint32_t k = 0; k < source_count; ++k) {
        if (ast_.at(args[k]).kind == NodeKind::Spread) return fail(ast_.at(args[k]), "spread");
        const std::uint32_t flags = operation | (has_destination && k + 1 == source_count ? 4u : 0u);
        if (!stage_operand(args[k], stage, flags)) return false;
    }
    std::uint16_t destination = 0;
    if (has_destination) {
        if (ast_.at(args[node.count - 1]).kind == NodeKind::Spread)
            return fail(ast_.at(args[node.count - 1]), "spread");
        if (!temp(destination)) return false;
        if (destination != stage + 1) return false;
        fb_->emit(OpCode::NewArray, destination, 0, 0);
        if (!stage_operand(args[node.count - 1], destination, static_cast<std::uint32_t>(operation | 8u)))
            return false;
        std::uint16_t flag_slot = 0;
        if (!temp(flag_slot)) return false;
        fb_->emit(OpCode::LoadI, flag_slot, static_cast<std::uint16_t>(operation));
        fb_->set_offset(site(node));
        const std::size_t at = fb_->emit(
            OpCode::CallNative, stage,
            static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(BuiltinId::PathStageCommit)), 3);
        fb_->note(at, std::string(spec.name));
    } else {
        std::uint16_t null_slot = 0, flag_slot = 0;
        if (!temp(null_slot) || !temp(flag_slot)) return false;
        fb_->emit(OpCode::LoadNull, null_slot);
        fb_->emit(OpCode::LoadI, flag_slot, static_cast<std::uint16_t>(operation));
        fb_->set_offset(site(node));
        const std::size_t at = fb_->emit(
            OpCode::CallNative, stage,
            static_cast<std::uint16_t>(kFirstBuiltin + static_cast<std::uint16_t>(BuiltinId::PathStageCommit)), 3);
        fb_->note(at, std::string(spec.name));
    }
    if (dst != stage) fb_->emit(OpCode::Move, dst, stage);
    fb_->release_to(mark);
    return builder_ok();
}

} // namespace nift::rt::detail
