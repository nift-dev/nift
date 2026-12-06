#include "rt/compiler_capture.h"
#include "rt/collection.h"

#include <string_view>
#include <utility>
#include <vector>

// rt-lint: cold-file compile-time analysis, once per unit

namespace nift::rt::detail {

bool lambda_body_has_inject(const Ast& ast, NodeId id) {
    std::vector<NodeId> stack{id};
    while (!stack.empty()) {
        const NodeId current = stack.back();
        stack.pop_back();
        if (current == kNoNode) continue;
        const Node& n = ast.at(current);
        if (n.kind == NodeKind::Call && n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident) {
            const std::string_view name = ast.text(ast.at(n.a));
            if (name == "inject" || (name.size() >= 8 && name.substr(name.size() - 8) == "::inject"))
                return true;
        }
        for (NodeId child : {n.a, n.b, n.c}) stack.push_back(child);
        const NodeId* list = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) stack.push_back(list[k]);
    }
    return false;
}
namespace {

constexpr int kGlobalOwner = -2;
constexpr int kMainOwner = -1;

struct Decl {
    NodeId node = kNoNode;
    int owner = kMainOwner;
};

class Scanner {
public:
    Scanner(const Ast& ast, const UnitKinds& kinds, const std::unordered_set<NodeId>& globals,
            std::unordered_set<NodeId>& captured, std::unordered_set<NodeId>& roots)
        : ast_(ast), kinds_(kinds), globals_(globals), captured_(captured), roots_(roots) {}

    void function(const Node& fn, int owner) {
        scopes_.clear();
        scopes_.emplace_back();
        const NodeId* params = ast_.list(fn);
        for (std::uint32_t k = 0; k < fn.count; ++k) add(ast_.text(ast_.at(params[k])), params[k], owner);
        node(fn.b, owner);
    }

    void program(const Node& root) {
        scopes_.clear();
        scopes_.emplace_back();
        const NodeId* list = ast_.list(root);
        for (std::uint32_t k = 0; k < root.count; ++k) {
            const Node& n = ast_.at(list[k]);
            if (n.kind == NodeKind::FnDecl || n.kind == NodeKind::StructDecl) continue;
            node(list[k], kMainOwner);
        }
    }

private:
    const Decl* find(std::string_view name) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope)
            for (auto entry = scope->rbegin(); entry != scope->rend(); ++entry)
                if (entry->first == name) return &entry->second;
        return nullptr;
    }

    void add(std::string_view name, NodeId node, int owner) {
        scopes_.back().emplace_back(name, Decl{node, owner});
    }

    void lambda(const Node& lambda, int outer_owner) {
        const int owner = next_owner_++;
        (void)outer_owner;
        if (lambda_body_has_inject(ast_, lambda.b)) {
            // The injected source can name any enclosing lexical binding.
            for (const auto& scope : scopes_)
                for (const auto& entry : scope)
                    if (entry.second.owner != kGlobalOwner) captured_.insert(entry.second.node);
        }
        scopes_.emplace_back();
        const NodeId* params = ast_.list(lambda);
        for (std::uint32_t k = 0; k < lambda.count; ++k) add(ast_.text(ast_.at(params[k])), params[k], owner);
        node(lambda.b, owner);
        scopes_.pop_back();
    }

    void ident(const Node& n, int owner) {
        const Decl* decl = find(ast_.text(n));
        if (decl != nullptr && decl->owner != owner && decl->owner != kGlobalOwner) {
            captured_.insert(decl->node);
            NodeId source = decl->node;
            while (selector_sources_.count(source)) {
                source = selector_sources_.at(source);
                roots_.insert(source);
            }
        }
    }

    void block(const Node& block, int owner) {
        scopes_.emplace_back();
        const NodeId* list = ast_.list(block);
        for (std::uint32_t k = 0; k < block.count; ++k) node(list[k], owner);
        scopes_.pop_back();
    }

    void node(NodeId id, int owner) {
        if (id == kNoNode) return;
        const Node& n = ast_.at(id);
        switch (n.kind) {
            case NodeKind::Call: {
                const Node& callee=ast_.at(n.a);
                if(callee.kind==NodeKind::Member&&ast_.at(callee.a).kind==NodeKind::Ident&&
                   kinds_.of(callee.a)==kKindArray) {
                    const int method=collection_method(ast_.text(ast_.at(callee.b)));
                    if(method>=0&&method<static_cast<int>(CollectionMethod::Map)) {
                        const Decl* decl=find(ast_.text(ast_.at(callee.a)));
                        if(decl&&selector_sources_.count(decl->node)) {
                            NodeId source=decl->node;
                            roots_.insert(source);
                            while(selector_sources_.count(source)) {
                                source=selector_sources_.at(source);roots_.insert(source);
                            }
                        }
                    }
                }
                break;
            }
            case NodeKind::Ident: ident(n, owner); return;
            case NodeKind::Lambda: lambda(n, owner); return;
            case NodeKind::Declare: {
                node(n.b, owner);  // the initializer cannot see the new binding
                if (n.a != kNoNode && ast_.at(n.a).kind == NodeKind::Ident) {
                    const NodeId target = n.a;
                    const int decl_owner = globals_.count(target) ? kGlobalOwner : owner;
                    add(ast_.text(ast_.at(target)), target, decl_owner);
                }
                return;
            }
            case NodeKind::Param: return;
            case NodeKind::Member: case NodeKind::SafeMember: node(n.a, owner); return;
            case NodeKind::Property: node(n.b, owner); return;
            case NodeKind::FnDecl: case NodeKind::StructDecl: case NodeKind::EnumDecl: return;
            case NodeKind::Block: block(n, owner); return;
            case NodeKind::If: {
                node(n.a, owner);
                node(n.b, owner);
                if (n.c != kNoNode) node(n.c, owner);
                return;
            }
            case NodeKind::For: {
                const Node& h = ast_.at(n.a);
                node(h.a, owner);
                NodeId source = kNoNode;
                if (ast_.at(h.a).kind == NodeKind::Ident)
                    if (const Decl* root = find(ast_.text(ast_.at(h.a)))) source = root->node;
                scopes_.emplace_back();
                const NodeId* names = ast_.list(h);
                for (std::uint32_t k = 0; k < h.count; ++k) {
                    add(ast_.text(ast_.at(names[k])), names[k], owner);
                    if (source != kNoNode && (!(h.flags & kFlagPairBinding) || k == 1))
                        selector_sources_[names[k]] = source;
                }
                add("loop", n.a, owner);
                node(n.b, owner);
                scopes_.pop_back();
                return;
            }
            case NodeKind::Try: {
                if (n.b != kNoNode) {
                    scopes_.emplace_back();
                    add(ast_.text(ast_.at(n.b)), n.b, owner);
                    node(n.a, owner);
                    node(n.c, owner);
                    scopes_.pop_back();
                } else {
                    node(n.a, owner);
                    node(n.c, owner);
                }
                return;
            }
            case NodeKind::While: {
                node(n.a, owner);
                node(n.b, owner);
                return;
            }
            default: break;
        }
        node(n.a, owner);
        node(n.b, owner);
        node(n.c, owner);
        const NodeId* list = ast_.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) node(list[k], owner);
    }

    const Ast& ast_;
    const UnitKinds& kinds_;
    const std::unordered_set<NodeId>& globals_;
    std::unordered_set<NodeId>& captured_;
    std::unordered_set<NodeId>& roots_;
    std::unordered_map<NodeId, NodeId> selector_sources_;
    std::vector<std::vector<std::pair<std::string_view, Decl>>> scopes_;
    int next_owner_ = 1 << 20;  // lambdas are distinct from function owners
};

} // namespace

void prepare_capture_bindings(const Ast& ast, NodeId root, const UnitPlan& plan, const UnitKinds& kinds,
                              std::unordered_set<NodeId>& top_level_decls,
                              std::unordered_set<NodeId>& captured,
                              std::unordered_set<NodeId>& selector_roots) {
    top_level_decls.clear();
    captured.clear();
    selector_roots.clear();
    const Node& program = ast.at(root);
    const NodeId* list = ast.list(program);
    for (std::uint32_t k = 0; k < program.count; ++k) {
        const Node& n = ast.at(list[k]);
        if (n.kind == NodeKind::Declare && n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident) {
            top_level_decls.insert(list[k]);
            top_level_decls.insert(n.a);
        }
    }
    Scanner scanner(ast, kinds, top_level_decls, captured, selector_roots);
    scanner.program(program);
    for (std::size_t f = 0; f < plan.functions.size(); ++f)
        scanner.function(ast.at(plan.functions[f]), static_cast<int>(f));
}

} // namespace nift::rt::detail
