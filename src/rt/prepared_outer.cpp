#include "rt/prepared_outer.h"

#include <string_view>
#include <unordered_map>

namespace nift::rt {

std::unordered_set<NodeId> prepared_lambda_literals(const Ast& ast) {
    std::unordered_map<std::string_view, std::size_t> names;
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& node = ast.at(id);
        if (node.kind == NodeKind::Ident || node.kind == NodeKind::Param) ++names[ast.text(node)];
    }
    std::unordered_set<NodeId> proven;
    for (NodeId id = 0; id < ast.size(); ++id) {
        const Node& lambda = ast.at(id);
        if (lambda.kind != NodeKind::Lambda || lambda.count != 1 ||
            (lambda.flags & (kFlagBlockBody | kFlagAsync))) continue;
        const Node& body = ast.at(lambda.b);
        if (body.kind != NodeKind::Binary || body.op != Op::Add || ast.at(body.a).kind != NodeKind::String ||
            ast.at(body.a).count != 0 || ast.at(body.b).kind != NodeKind::Ident) continue;
        const Node& parameter = ast.at(ast.list(lambda)[0]);
        const auto name = ast.text(parameter);
        if (!(parameter.flags & kFlagVariadic) && ast.text(ast.at(body.b)) == name && names.at(name) == 2)
            proven.insert(id);
    }
    return proven;
}

} // namespace nift::rt
