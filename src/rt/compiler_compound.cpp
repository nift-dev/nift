#include "rt/compiler_compound.h"
#include "rt/literal.h"
#include "rt/module_link.h"

// D2 family B (owner rulings 03:27/03:29): a compound assignment on a variable
// (`x op= g()`, `s += k()`) reads its target before the right-hand side, once,
// left to right, in every context (sessions included). Three things stay
// separate: the captured operand (the snapshot `t`), the binding as the rhs
// left it, and the final write-back. A fatal failure before the commit
// (overflow, the binding-type check, a string-append memory fault) leaves the
// binding as the rhs left it: no rollback to the snapshot, no partial commit.
//
// Taken only when the rhs can rebind (may_rebind); otherwise compound_op's
// in-place path (linear `s += t`) runs unchanged. On this path the operation
// runs on the snapshot, which the binding may still share; a string `+=` whose
// binding the rhs left unchanged appends in place (2b), so that path stays
// linear (cost: docs/runtime-2/checkpoints/combined-b3-b5.md section 27).

namespace nift::rt::detail {

bool UnitCompiler::compound_snapshot(const Node& node, const Binding& b) {
    const Node& target = ast_.at(node.a);
    const std::string_view name = text(target);
    const std::uint16_t mark = fb_->top();
    const bool indirect = b.cell || b.upvalue;
    std::uint16_t t = 0, value = 0, binding_type = b.type_reg;
    // 1. The snapshot.
    if (indirect) {
        if (!read_binding(b, t)) return false;
    } else if (b.global) {
        if (loop_reachable()) {
            fb_->set_offset(node.begin);
            global_check_defined(b.reg, name);
        }
        if (!global_read_value(b.reg, t, name)) return false;
    } else {
#if defined(NIFT_D2_MUTANT) && NIFT_D2_MUTANT == 4
        t = b.reg;  // D2-4: an own register's snapshot is the register itself (read late again)
#else
        if (!temp(t)) return false;
        fb_->emit(OpCode::Move, t, b.reg);
#endif
    }
    // 2. The rhs (it may rebind the binding; the snapshot is not affected).
    if (!expr_any(node.b, value)) return false;
#if defined(NIFT_D2_MUTANT) && NIFT_D2_MUTANT == 5
    // D2-5: the number operation runs through the restore form (the snapshot put back, then
    // the in-place path): a fatal operation rolls the binding back to the snapshot.
    if (((kinds(node.a) | kinds(node.b)) & ~kKindNumber) == 0) {
        std::uint16_t untyped = 0;
        if (indirect) {
            if (!fb_->constant(Value::integer(-1), untyped) || !store_binding(b, t, untyped)) return false;
        } else if (b.global) {
            fb_->emit(OpCode::SetGlobal, b.reg, t);
        } else {
            fb_->emit(OpCode::Move, b.reg, t);
        }
    }
#endif
    // 2b. A string `+=` whose binding still holds a value equal to the snapshot (the rhs left it
    // unchanged) appends in place on the binding, exactly as compound_op does: the operands are
    // equal, so the result is the same, and `s += f(x)` loops stay linear (the binding's string is
    // unshared once the snapshot is dropped). Cells keep the snapshot path (never in place).
    std::size_t done = 0;
    std::uint16_t current = b.reg;
#if defined(NIFT_D2_MUTANT) && NIFT_D2_MUTANT == 8
    const bool unchanged_path = false;  // D2-8: every such append copies (s += f(i) is quadratic)
#else
    const bool unchanged_path = true;
#endif
    const bool strings = node.op == Op::AddAssign && kinds(node.a) == kKindString && kinds(node.b) == kKindString;
    if (unchanged_path && !indirect && strings) {
        std::uint16_t reg = b.reg, type = b.type_reg;
        if (b.global && !global_read(b.reg, current)) return false;
        fb_->set_offset(node.begin);
#if defined(NIFT_D2_MUTANT) && NIFT_D2_MUTANT == 7
        const std::size_t changed = 0;  // D2-7: the in-place append without the unchanged-binding check
#else
        const std::size_t changed = fb_->emit(OpCode::JmpNotEq, t, current);
#endif
        fb_->emit(OpCode::LoadNull, t);
        if (current != b.reg) fb_->emit(OpCode::LoadNull, current);
        if (b.global && (!global_take(b, reg, name) || !global_read(b.type_reg, type))) return false;
        fb_->set_offset(node.begin);
        fb_->emit(OpCode::AddAssign, reg, value);
        {
            const auto saved_flags = fb_->flags();
            fb_->set_flags(static_cast<std::uint8_t>(saved_flags & ~kInstrLoopPath));
            fb_->note(fb_->emit(OpCode::CheckType, reg, type), std::string(name));
            fb_->set_flags(saved_flags);
        }
        if (b.global) global_put(b, reg);
        done = fb_->emit(OpCode::Jmp);
        if (changed != 0 && !fb_->patch(changed, fb_->here())) return builder_ok();
    }
    // 3. The operation, on the snapshot (its errors at the statement, as before).
    fb_->set_offset(node.begin);
    switch (node.op) {
        case Op::AddAssign: fb_->emit(OpCode::AddAssign, t, value); break;
        case Op::SubAssign: fb_->emit(OpCode::Sub, t, t, value); break;
        case Op::MulAssign: fb_->emit(OpCode::Mul, t, t, value); break;
        case Op::DivAssign: fb_->emit(OpCode::Div, t, t, value); break;
        case Op::ModAssign: fb_->emit(OpCode::Mod, t, t, value); break;
        default: return fail(node, "compound-operator");
    }
    const bool package_scope = plan_.linked && plan_.linked->locate(node.begin).module > 0;
    const bool ordinary_local = b.decl_from_expression;
    const bool imprecise = (is_imprecise(kinds(node.a) | kinds(node.b)) &&
                            !((kinds(node.a) | kinds(node.b)) & kKindUnknown));
    const bool runtime_overlap = b.decl_kinds != 0 &&
        (kinds(node.a) & b.decl_kinds) != 0 && (kinds(node.a) & ~b.decl_kinds) != 0;
    if (!ordinary_local && !imprecise && !runtime_overlap &&
        (package_scope ? ((loop_region() || loop_type_error_ambiguous()) && binding_error_certain(b, kinds(node.a)))
                       : (loop_reachable() && binding_error_possible(b, kinds(node.a)))))
        return fail(node, "context:assignment-error");
    // 4. The binding-type check, then the write-back (nothing is written before it).
    if (indirect) {
        std::uint16_t untyped = 0;
        if (!fb_->constant(Value::integer(-1), untyped)) return builder_ok();
        const auto saved_flags = fb_->flags();
        fb_->set_flags(static_cast<std::uint8_t>(saved_flags & ~kInstrLoopPath));  // canonical compound wording
        if (!store_binding(b, t, untyped)) return false;
        fb_->set_flags(saved_flags);
        fb_->note(fb_->here() - 1u, std::string(name));
    } else {
        if (b.global && !global_read(b.type_reg, binding_type)) return false;  // after the rhs, as before
        {
            const auto saved_flags = fb_->flags();
            fb_->set_flags(static_cast<std::uint8_t>(saved_flags & ~kInstrLoopPath));
            fb_->note(fb_->emit(OpCode::CheckType, t, binding_type), std::string(name));
            fb_->set_flags(saved_flags);
        }
        if (b.global) fb_->emit(OpCode::SetGlobal, b.reg, t);  // a plain put: nothing was taken
        else if (t != b.reg) fb_->emit(OpCode::Move, b.reg, t);
    }
    // The snapshot's reference is dropped, so the binding's string is unshared again and the next
    // `s += t` appends in place without a first copy.
    if (done != 0 && !fb_->patch(done, fb_->here())) return builder_ok();
    if (t >= mark) fb_->emit(OpCode::LoadNull, t);
    if (current != b.reg) fb_->emit(OpCode::LoadNull, current);
    fb_->release_to(mark);
    return builder_ok();
}

bool UnitCompiler::compound_op(const Node& node, const Binding& b) {
    const Node& target = ast_.at(node.a);
    const std::uint16_t mark = fb_->top();
    // CP12b: a global is updated in a register taken from main's slot (after
    // the right-hand side, which may read it) and stored back.
    std::uint16_t reg = b.reg, binding_type = b.type_reg, value = 0;
    const bool indirect = b.cell || b.upvalue;
    Value small;
    const Node* rhs = node.kind == NodeKind::IncDec ? nullptr : &ast_.at(node.b);
    const bool immediate = rhs != nullptr && node.op == Op::AddAssign && rhs->kind == NodeKind::Number &&
                           decode_number_literal(text(*rhs), small) && small.is(Kind::Int) && small.as_int() <= 32767;
#if !(defined(NIFT_D2_MUTANT) && NIFT_D2_MUTANT == 3)  // D2-3: the target is read after the rhs again
    if (rhs != nullptr && !immediate && may_rebind(node.b)) return compound_snapshot(node, b);  // D2 family B
#endif
    if (rhs != nullptr && !immediate && !expr_any(node.b, value)) return false;
    if (indirect) {
        if (!read_binding(b, reg)) return false;
    } else if (b.global && ((loop_reachable() &&
                             (fb_->set_offset(node.begin), !global_check_defined(b.reg, text(target)))) ||
                            !global_take(b, reg, text(target)) || !global_read(b.type_reg, binding_type))) {
        return false;
    }
    fb_->set_offset(node.begin);
    if (node.kind == NodeKind::IncDec) {
        const bool up = node.op == Op::PreInc || node.op == Op::PostInc;
        fb_->emit(OpCode::AddI, reg, reg, jump_operand(up ? 1 : -1));
    } else if (immediate) {
        fb_->emit(OpCode::AddI, reg, reg, jump_operand(static_cast<int>(small.as_int())));
    } else {
        switch (node.op) {
            case Op::AddAssign: fb_->emit(OpCode::AddAssign, reg, value); break;
            case Op::SubAssign: fb_->emit(OpCode::Sub, reg, reg, value); break;
            case Op::MulAssign: fb_->emit(OpCode::Mul, reg, reg, value); break;
            case Op::DivAssign: fb_->emit(OpCode::Div, reg, reg, value); break;
            case Op::ModAssign: fb_->emit(OpCode::Mod, reg, reg, value); break;
            default: return fail(node, "compound-operator");
        }
    }
    const bool package_scope = plan_.linked && plan_.linked->locate(node.begin).module > 0;
    const bool ordinary_local = b.decl_from_expression;
    const bool imprecise = is_imprecise(kinds(node.a) | kinds(node.b));
    const bool runtime_overlap = b.decl_kinds != 0 &&
        (kinds(node.a) & b.decl_kinds) != 0 && (kinds(node.a) & ~b.decl_kinds) != 0;
    if (!ordinary_local && !imprecise && !runtime_overlap &&
        (package_scope ? ((loop_region() || loop_type_error_ambiguous()) && binding_error_certain(b, kinds(node.a)))
                       : (loop_reachable() && binding_error_possible(b, kinds(node.a)))))
        return fail(node, "context:assignment-error");
    if (indirect) {
        std::uint16_t untyped = 0;
        if (!fb_->constant(Value::integer(-1), untyped)) return builder_ok();
        const auto saved_flags = fb_->flags();
        fb_->set_flags(static_cast<std::uint8_t>(saved_flags & ~kInstrLoopPath));  // canonical compound wording
        if (!store_binding(b, reg, untyped)) return false;
        fb_->set_flags(saved_flags);
        fb_->note(fb_->here() - 1u, std::string(text(target)));
    } else {
        const auto saved_flags = fb_->flags();
        fb_->set_flags(static_cast<std::uint8_t>(saved_flags & ~kInstrLoopPath));  // canonical compound wording
        const std::size_t check = fb_->emit(OpCode::CheckType, reg, binding_type);
        fb_->set_flags(saved_flags);
        fb_->note(check, std::string(text(target)));
        if (b.global) global_put(b, reg);
    }
    fb_->release_to(mark);
    return builder_ok();
}


} // namespace nift::rt::detail
