#include "rt/infer_safe.h"
#include "rt/infer_walk.h"

namespace nift::rt::infer_detail {

namespace {
NodeId infer_receiver_root(const Ast& ast, NodeId id) {
    const Node* node = &ast.at(id);
    while (node->kind == NodeKind::Member || node->kind == NodeKind::Index ||
           node->kind == NodeKind::SafeMember || node->kind == NodeKind::SafeIndex) {
        id = node->a;
        node = &ast.at(id);
    }
    return id;
}
bool infer_grouped_receiver(const Ast& ast, const Node& node) {
    return node.begin < ast.at(infer_receiver_root(ast, node.a)).begin;
}
} // namespace

bool grouped_callee_expr(const Ast& ast, NodeId id) {
    const Node& callee = ast.at(id);
    const std::string_view src = ast.source();
    std::uint32_t begin = callee.begin, end = callee.end;
    bool grouped = false;
    while (begin > 0 && end < src.size()) {
        std::uint32_t open = begin;
        while (open > 0 && (src[open - 1] == ' ' || src[open - 1] == '\t')) --open;
        if (open == 0 || src[open - 1] != '(') break;
        std::uint32_t close = end;
        while (close < src.size() && (src[close] == ' ' || src[close] == '\t')) ++close;
        if (close >= src.size() || src[close] != ')') break;
        begin = open - 1;
        end = close + 1;
        grouped = true;
    }
    return grouped;
}

bool grouped_receiver_expr(const Ast& ast, NodeId id) {
    return infer_grouped_receiver(ast, ast.at(id));
}

bool safe_chain_expr(const Ast& ast, NodeId id) {
    if (id == kNoNode) return false;
    const Node& node = ast.at(id);
    switch (node.kind) {
        case NodeKind::SafeMember: case NodeKind::SafeIndex: return true;
        case NodeKind::Member: case NodeKind::Index:
            if (infer_grouped_receiver(ast, node)) return false;
            return safe_chain_expr(ast, node.a);
        case NodeKind::Call:
            if (infer_grouped_receiver(ast, node)) return false;
            return safe_chain_expr(ast, node.a);
        default: return false;
    }
}

TyRef safe_null_result(const TyRef& value, bool safe) {
    return safe ? unite(value, kinds_ty(kKindNull)) : value;
}

TyRef safe_value(const TyRef& value, const TyRef& receiver, bool safe) {
    return safe_null_result(value, safe && (receiver->any || (receiver->kinds & kKindNull) != 0));
}

} // namespace nift::rt::infer_detail

namespace nift::rt::infer_detail {

int Inference::receiver_struct(NodeId object) {
    const Node& o = ast_.at(object);
    if (o.kind == NodeKind::Ident && ast_.text(o) == "this" &&  // rt-lint: allow-string-compare compile time
        current_struct() >= 0)  // B4 N3: outside a struct, `this` is an ordinary binding
        return record(object, any_ty()), current_struct();
    return receiver_struct(object, expr(object));
}

} // namespace nift::rt::infer_detail
