#include "rt/compiler_handle_callbacks.h"

#include "rt/collection.h"

#include <unordered_set>

namespace nift::rt::detail {

namespace {

bool callable_returns_handle(const Ast& ast, NodeId callable, const UnitKinds& kinds) {
    const Node& node = ast.at(callable);
    if (node.kind == NodeKind::Lambda) {
        if ((node.flags & kFlagBlockBody) == 0) return (kinds.of(node.b) & kKindHandle) != 0;
    } else if (node.kind != NodeKind::FnDecl) {
        return false;
    }
    std::vector<NodeId> stack{node.b};
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        if (id == kNoNode) continue;
        const Node& current = ast.at(id);
        if (current.kind == NodeKind::Return && current.a != kNoNode && (kinds.of(current.a) & kKindHandle) != 0)
            return true;
        if (current.kind == NodeKind::FnDecl || current.kind == NodeKind::Lambda) continue;
        for (NodeId child : {current.a, current.b, current.c})
            if (child != kNoNode) stack.push_back(child);
        const NodeId* list = ast.list(current);
        for (std::uint32_t k = 0; k < current.count; ++k)
            if (list[k] != kNoNode) stack.push_back(list[k]);
    }
    return false;
}

bool stores_callback_result(CollectionMethod method) {
    switch (method) {
        case CollectionMethod::Map: case CollectionMethod::Filter: case CollectionMethod::Sort:
        case CollectionMethod::SortBy: case CollectionMethod::GroupBy: case CollectionMethod::IndexBy:
        case CollectionMethod::CountBy: case CollectionMethod::GroupByEach: case CollectionMethod::UniqueBy:
        case CollectionMethod::Partition: case CollectionMethod::MinBy: case CollectionMethod::MaxBy:
        case CollectionMethod::Any: case CollectionMethod::All: case CollectionMethod::Find:
        case CollectionMethod::FindIndex: case CollectionMethod::Count: return true;
        default: return false;  // Reduce returns its callback result directly, not in an aggregate.
    }
}

NodeId callback_callable(const Ast& ast, NodeId argument, const UnitPlan& plan) {
    const Node& node = ast.at(argument);
    if (node.kind == NodeKind::Lambda) return argument;
    if (node.kind != NodeKind::Ident) return kNoNode;
    const auto found = plan.index.find(ast.text(node));
    return found == plan.index.end() ? kNoNode : plan.functions[found->second - 1u];
}

bool passed_to_storing_aggregate_method(const Ast& ast, NodeId callable, const UnitKinds& kinds,
                                        const UnitPlan& plan) {
    std::unordered_set<std::string_view> aliases;
    const Node& declaration = ast.at(callable);
    if ((declaration.kind == NodeKind::FnDecl || declaration.kind == NodeKind::Lambda) &&
        declaration.a != kNoNode && ast.at(declaration.a).kind == NodeKind::Ident)
        aliases.insert(ast.text(ast.at(declaration.a)));
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& node = ast.at(id);
        if ((node.kind == NodeKind::Declare || node.kind == NodeKind::Assign) && node.a != kNoNode &&
            node.b == callable && ast.at(node.a).kind == NodeKind::Ident)
            aliases.insert(ast.text(ast.at(node.a)));
    }
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& call = ast.at(id);
        if (call.kind != NodeKind::Call || call.a == kNoNode) continue;
        const Node& callee = ast.at(call.a);
        if (callee.kind != NodeKind::Member) continue;
        const int method = collection_method(ast.text(ast.at(callee.b)));
        if (!(kinds.of(callee.a) & kKindArray) || method < 0 ||
            !stores_callback_result(static_cast<CollectionMethod>(method))) continue;
        const NodeId* args = ast.list(call);
        for (std::uint32_t k = 0; k < call.count; ++k) {
            if (callback_callable(ast, args[k], plan) == callable) return true;
            const Node& argument = ast.at(args[k]);
            if (argument.kind == NodeKind::Ident && aliases.count(ast.text(argument)) != 0) return true;
        }
    }
    return false;
}

} // namespace

bool handle_in_aggregate_callback(const Ast& ast, NodeId id, const std::vector<NodeId>& parent,
                                  const UnitKinds& kinds, const UnitPlan& plan) {
    NodeId current = id;
    while (current < parent.size()) {
        const NodeId p = parent[current];
        if (p == kNoNode) break;
        const Node& node = ast.at(p);
        if ((node.kind == NodeKind::Lambda || node.kind == NodeKind::FnDecl) &&
            callable_returns_handle(ast, p, kinds) && passed_to_storing_aggregate_method(ast, p, kinds, plan))
            return true;
        current = p;
    }
    return false;
}

} // namespace nift::rt::detail
