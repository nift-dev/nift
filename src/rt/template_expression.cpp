#include "rt/template_expression.h"

#include "rt/ast.h"
#include "rt/parser.h"
#include "rt/unit_check.h"

#include <algorithm>
#include <vector>

// rt-lint: cold-file admission inventory, before any template execution
namespace nift::rt::template_detail {
namespace {

bool host_call(std::string_view name) {
    return name == "getenv" || name == "exists" || name == "is_file" || name == "is_dir" ||
           name == "open" || name == "inject";
}

bool admitted_call(std::string_view name) {
    constexpr std::string_view names[] = {
        "html_escape", "attr_escape", "url_encode", "len", "length", "size", "type",
        "min", "max", "getenv", "exists", "is_file", "is_dir", "open", "inject",
        "validate", "copy", "deepcopy", "to_string"
    };
    return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

bool admitted_method(std::string_view name) {
    constexpr std::string_view names[] = {
        "size", "length", "empty", "contains", "get", "keys", "values", "entries",
        "first", "last", "to_string", "to_int", "to_double", "trim", "to_lower", "to_upper",
        "replace", "split", "join", "slice", "index_of"
    };
    return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

bool admitted_node(const Ast& ast, const Node& node, const std::set<std::string>& variables, bool& host) {
    auto admitted_children = [&](const Node& n) {
        if (n.a != kNoNode && !admitted_node(ast, ast.at(n.a), variables, host)) return false;
        if (n.b != kNoNode && !admitted_node(ast, ast.at(n.b), variables, host)) return false;
        if (n.c != kNoNode && !admitted_node(ast, ast.at(n.c), variables, host)) return false;
        const NodeId* list = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k)
            if (list[k] != kNoNode && !admitted_node(ast, ast.at(list[k]), variables, host)) return false;
        return true;
    };
    switch (node.kind) {
        case NodeKind::Number: case NodeKind::True: case NodeKind::False: case NodeKind::Null:
        case NodeKind::Unary: case NodeKind::Binary: case NodeKind::Logical:
        case NodeKind::Coalesce: case NodeKind::Ternary: case NodeKind::Array:
            return admitted_children(node);
        case NodeKind::String:
            return node.count == 0;
        case NodeKind::Ident:
            return variables.count(std::string(ast.text(node))) != 0;
        case NodeKind::Member: case NodeKind::SafeMember: {
            if (node.a == kNoNode || !admitted_node(ast, ast.at(node.a), variables, host)) return false;
            const Node& member = ast.at(node.b);
            return member.kind == NodeKind::Ident || member.kind == NodeKind::String;
        }
        case NodeKind::Index: case NodeKind::SafeIndex:
            return node.a != kNoNode && node.b != kNoNode &&
                   admitted_node(ast, ast.at(node.a), variables, host) &&
                   admitted_node(ast, ast.at(node.b), variables, host);
        case NodeKind::Call: {
            if (node.a == kNoNode) return false;
            const Node& callee = ast.at(node.a);
            if (callee.kind == NodeKind::Ident) {
                const auto name = ast.text(callee);
                if (!admitted_call(name)) return false;
                if (host_call(name)) host = true;
            } else if (callee.kind == NodeKind::Member || callee.kind == NodeKind::SafeMember) {
                const Node& method = ast.at(callee.b);
                if (method.kind != NodeKind::Ident || !admitted_method(ast.text(method))) return false;
                if (callee.a == kNoNode || !admitted_node(ast, ast.at(callee.a), variables, host)) return false;
            } else return false;
            const NodeId* list = ast.list(node);
            for (std::uint32_t k = 0; k < node.count; ++k)
                if (list[k] != kNoNode && !admitted_node(ast, ast.at(list[k]), variables, host)) return false;
            return true;
        }
        default: return false;
    }
}

} // namespace

bool expression_allowed(std::string_view expression, const std::set<std::string>& variables, bool* host_effects) {
    if (expression.empty() || expression.size() > 1024 * 1024) return false;
    Ast ast(expression);
    const auto root = parse_expression(ast, 0, static_cast<std::uint32_t>(expression.size()));
    if (root == kNoNode || !check_unit_depth(ast, root).ok) return false;
    const auto& node = ast.at(root);
    const auto whitespace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    for (std::size_t k = node.end; k < expression.size(); ++k)
        if (!whitespace(static_cast<unsigned char>(expression[k]))) return false;
    bool host = false;
    if (!admitted_node(ast, node, variables, host)) return false;
    if (host_effects) *host_effects = host;
    return true;
}

} // namespace nift::rt::template_detail
