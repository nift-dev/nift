#include "rt/compiler_process.h"
#include "rt/compiler_expr.h"
#include "rt/literal.h"
#include "rt/infer_types.h"
#include "rt/module_link.h"
#include "rt/native.h"
#include "rt/string.h"

// rt-lint: cold-file process call shape and literal validation
namespace nift::rt::detail {

bool package_process_scope(const UnitPlan& plan, const Node& call) {
    // D-065 package amendment: imported-module code. Entry scripts keep
    // their original refusal contracts, including the read-limit witnesses.
    return plan.linked && plan.linked->locate(call.begin).module > 0;
}

bool process_program_literal(const Ast& ast, const Node& call) {
    if (!call.count) return false;
    const Node& program = ast.at(ast.list(call)[0]);
    Value decoded;
    if (program.kind != NodeKind::String || program.count ||
        !decode_string_literal(ast.text(program), decoded) || !decoded.is(Kind::String))
        return false;
    const auto executable = string_view_of(decoded);
    return !executable.empty() &&
           executable.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") ==
               std::string_view::npos;
}

const Node* process_pipeline_command(const Ast& ast, const Node& node, NodeId& output) {
    const Node& method = ast.at(node.a);
    if (method.kind != NodeKind::Member || node.count || ast.text(ast.at(method.b)) != "run") return nullptr;
    const Node& redirect = ast.at(method.a);
    if (redirect.kind != NodeKind::Call || redirect.count != 1) return nullptr;
    const Node& redirect_method = ast.at(redirect.a);
    if (redirect_method.kind != NodeKind::Member || ast.text(ast.at(redirect_method.b)) != "stdout") return nullptr;
    const Node& command = ast.at(redirect_method.a);
    if (command.kind != NodeKind::Call) return nullptr;
    const Node& callee = ast.at(command.a);
    if (callee.kind != NodeKind::Ident || ast.text(callee) != "cmd") return nullptr;
    output = ast.list(redirect)[0];
    return &command;
}

int UnitCompiler::process_call(const Node& node, const Node& command, NodeId output, std::uint16_t dst) {
    // R2: any computed program is admitted; the native validates the reached
    // value and renders scalar arguments. cmd() builders take the separate
    // process_command_call path below.
    if (output != kNoNode) return -1;
    const bool package = package_process_scope(plan_, node);
    const bool legacy_run = !package;
    const auto* args = ast_.list(command);
    const std::uint32_t count = command.count;
    const auto base = fb_->top();
    if (count > kCallWindowMask) return fail(node, "limit:arguments");
    if (!operand_window(base, count)) return 0;
    using natives::BuiltinId;
    const auto native = [&](BuiltinId id, std::uint16_t slot, std::uint16_t argc, const Node& origin) {
        fb_->set_offset(site(origin));
        return fb_->emit(OpCode::CallNative, slot, kFirstBuiltin + static_cast<std::uint16_t>(id), argc);
    };
    native(BuiltinId::ProcessCheck, base, 0, node);
    for (std::uint32_t k = 0; k < command.count; ++k) {
        const Node& arg = ast_.at(args[k]);
        const bool spread = arg.kind == NodeKind::Spread;
        const auto slot = static_cast<std::uint16_t>(base + k);
        if (!window_value(spread ? arg.a : args[k], slot)) return 0;
        native(spread ? BuiltinId::ProcessSpread : BuiltinId::ProcessArg, slot, 1, arg);
    }
    const std::size_t run_at = native(BuiltinId::ProcessRun, base, static_cast<std::uint16_t>(count), node);
    if (legacy_run) fb_->mark_process_legacy(fb_->note(run_at, std::string()));
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    fb_->release_to(base);
    return builder_ok();
}

int UnitCompiler::process_command_call(const Node& node, std::uint16_t dst) {
    // cmd(program, args...): evaluate and validate operands left to right with
    // the same argument helpers as run(), then build a first-class Command
    // value. Construction is allowed under NIFT_NO_PROCESS; only run() refuses.
    const std::uint32_t count = node.count;
    const auto base = fb_->top();
    if (count > kCallWindowMask || count + 1u > kCallWindowMask) return fail(node, "limit:arguments");
    // ProcessArg/ProcessSpread take argc=2 to select the cmd() diagnostic. The
    // extra register is part of the call window, so reserve and initialize it:
    // otherwise the VM would release an uninitialized slot.
    if (!operand_window(base, static_cast<std::uint16_t>(count + 1u))) return 0;
    using natives::BuiltinId;
    const auto native = [&](BuiltinId id, std::uint16_t slot, std::uint16_t argc, const Node& origin) {
        fb_->set_offset(site(origin));
        return fb_->emit(OpCode::CallNative, slot, kFirstBuiltin + static_cast<std::uint16_t>(id), argc);
    };
    const auto* args = ast_.list(node);
    for (std::uint32_t k = 0; k < count; ++k) {
        const Node& arg = ast_.at(args[k]);
        const bool spread = arg.kind == NodeKind::Spread;
        const auto slot = static_cast<std::uint16_t>(base + k);
        if (!window_value(spread ? arg.a : args[k], slot)) return 0;
        fb_->emit(OpCode::LoadNull, static_cast<std::uint16_t>(slot + 1));
        native(spread ? BuiltinId::ProcessSpread : BuiltinId::ProcessArg, slot, 2, arg);
    }
    native(BuiltinId::ProcessCmd, base, static_cast<std::uint16_t>(count), node);
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    fb_->release_to(base);
    return builder_ok();
}

int UnitCompiler::process_pipeline(const Node& node, std::uint16_t dst) {
    // R2 replaced the literal pipeline shape with first-class Command values;
    // method calls on a Command now bind through the ordinary method path.
    (void)node;
    (void)dst;
    return -1;
}
} // namespace nift::rt::detail
