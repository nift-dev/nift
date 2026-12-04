#include "rt/prepared.h"
// rt-lint: cold-file compile-time analysis, once per unit
#include "rt/prepared_outer.h"
#include <vector>
namespace nift::rt {
namespace {

// Pushes the children of `n` so that they pop in pre-order (a, b, c, list).
void push_children(const Ast& ast, const Node& n, std::vector<NodeId>& stack) {
    const NodeId* list = ast.list(n);
    for (std::uint32_t k = n.count; k-- > 0;)
        if (list[k] != kNoNode) stack.push_back(list[k]);
    for (NodeId child : {n.c, n.b, n.a})
        if (child != kNoNode) stack.push_back(child);
}

// Pre-order walk of the subtree `id`; stops (returns false) when `visit`
// (bool(NodeId, const Node&)) does. Iterative (review round 3, F3): no
// tree shape can exhaust the C++ stack here.
template <class Visit> bool walk(const Ast& ast, NodeId id, const Visit& visit) {
    if (id == kNoNode) return true;
    std::vector<NodeId> stack{id};
    while (!stack.empty()) {
        const NodeId next = stack.back();
        stack.pop_back();
        const Node& n = ast.at(next);
        if (!visit(next, n)) return false;
        push_children(ast, n, stack);
    }
    return true;
}
class Analysis {
public:
    Analysis(const Ast& ast, NodeId root, const UnitPlan& plan)
        : ast_(ast), root_(root), plan_(plan) {}

    PreparedRefusal run(bool standalone) {
        if (standalone) result_.lambda_literals = prepared_lambda_literals(ast_);
        mark_prepared_functions();
        result_.loop_called = marked_;
        return result_;
    }

private:
    int callee_index(const Node& call) const {
        if (call.kind != NodeKind::Call || ast_.at(call.a).kind != NodeKind::Ident) return -1;
        const auto fn = plan_.index.find(ast_.text(ast_.at(call.a)));
        return fn == plan_.index.end() ? -1 : static_cast<int>(fn->second) - 1;
    }

    void mark_calls(NodeId id) {
        walk(ast_, id, [this](NodeId, const Node& n) {
            const int f = callee_index(n);
            if (f >= 0 && !marked_[static_cast<std::size_t>(f)] &&  // CP22: a task runs canonically
                !(ast_.at(plan_.functions[static_cast<std::size_t>(f)]).flags & kFlagAsync)) {
                marked_[static_cast<std::size_t>(f)] = true;
                pending_.push_back(static_cast<std::size_t>(f));
            }
            return true;
        });
    }

    // Seeds: calls in any loop condition or body; then every call in the body
    // of a marked function, each body walked once (a worklist: re-review N2).
    void mark_prepared_functions() {
        marked_.assign(plan_.functions.size(), false);
        walk(ast_, root_, [this](NodeId id, const Node& n) {
            if (n.kind == NodeKind::While || n.kind == NodeKind::For) mark_calls(id);
            return true;
        });
        while (!pending_.empty()) {
            const std::size_t f = pending_.back();
            pending_.pop_back();
            mark_calls(ast_.at(plan_.functions[f]).b);
        }
    }

    const Ast& ast_;
    NodeId root_;
    const UnitPlan& plan_;
    std::vector<bool> marked_;
    std::vector<std::size_t> pending_;  // marked functions whose bodies are not walked yet
    PreparedRefusal result_;
};

} // namespace

PreparedRefusal check_prepared_contexts(const Ast& ast, NodeId root, const UnitPlan& plan, const UnitKinds* kinds,
                                       bool standalone) {
    static_cast<void>(kinds);
    return Analysis(ast, root, plan).run(standalone);
}

} // namespace nift::rt
