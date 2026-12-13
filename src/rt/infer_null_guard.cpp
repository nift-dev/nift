#include "rt/infer_null_guard.h"

namespace nift::rt::infer_detail {

// A sole return reads the same binding as the immediately preceding test.
// Leave flow and binding types unchanged; only the returned value is non-null.
NodeId nonnull_return(const Ast& ast, const Node& branch) {
    const auto& test = ast.at(branch.a);
    if (test.kind != NodeKind::Binary || test.op != Op::Ne ||
        ast.at(test.a).kind != NodeKind::Ident || ast.at(test.b).kind != NodeKind::Null) return kNoNode;
    const auto& body = ast.at(branch.b);
    if (body.count != 1) return kNoNode;
    const auto& ret = ast.at(ast.list(body)[0]);
    if (ret.kind != NodeKind::Return || (ret.flags & kFlagBare) || ret.a == kNoNode) return kNoNode;
    const auto& value = ast.at(ret.a);
    return value.kind == NodeKind::Ident && ast.text(value) == ast.text(ast.at(test.a)) ? ret.a : kNoNode;
}

// Owner decision (benchmark compatibility): after `if (x == null) { break }`
// (or return/throw/continue), the rest of the block can treat x as non-null.
// This is a local flow refinement; the saved binding type is restored at the
// end of the block so it never leaks across branches or units.
NodeId null_guard(const Ast& ast, NodeId id) {
    const Node& n = ast.at(id);
    if (n.kind != NodeKind::If || n.a == kNoNode) return kNoNode;
    const Node& cond = ast.at(n.a);
    if (cond.kind != NodeKind::Binary || cond.op != Op::Eq) return kNoNode;
    const auto is_null = [&](NodeId x) { return x != kNoNode && ast.at(x).kind == NodeKind::Null; };
    NodeId name = kNoNode;
    if (cond.a != kNoNode && ast.at(cond.a).kind == NodeKind::Ident && is_null(cond.b)) name = cond.a;
    else if (is_null(cond.a) && cond.b != kNoNode && ast.at(cond.b).kind == NodeKind::Ident) name = cond.b;
    if (name == kNoNode || n.b == kNoNode) return kNoNode;
    const Node& branch = ast.at(n.b);
    if (branch.kind != NodeKind::Block || branch.count == 0) return kNoNode;
    const Node& last = ast.at(ast.list(branch)[branch.count - 1]);
    return last.kind == NodeKind::Break || last.kind == NodeKind::Continue ||
           last.kind == NodeKind::Return || last.kind == NodeKind::Throw ? name : kNoNode;
}
} // namespace nift::rt::infer_detail
