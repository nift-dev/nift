#include "rt/resolver.h"

#include "rt/alias.h"
#include "rt/binding_rules.h"
#include "rt/native.h"
#include "rt/native_qualifier.h"
#include "rt/structs.h"

namespace nift::rt {

bool Scopes::declared_here(std::string_view name) const {
    if (scopes_.empty()) return false;
    for (const auto& entry : scopes_.back())
        if (entry.first == name) return true;
    return false;
}

bool Scopes::declare(std::string_view name, const Binding& binding) {
    if (declared_here(name)) return false;
    scopes_.back().emplace_back(name, binding);
    return true;
}

bool Scopes::update(std::string_view name, const Binding& binding) {
    for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope)
        for (auto& entry : *scope)
            if (entry.first == name) { entry.second = binding; return true; }
    return false;
}

const Binding* Scopes::find(std::string_view name) const {
    for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope)
        for (auto entry = scope->rbegin(); entry != scope->rend(); ++entry)
            if (entry->first == name) return &entry->second;
    return nullptr;
}

namespace {

bool reject(UnitPlan& plan, const Node& node, std::string reason) {
    plan.ok = false;
    plan.reason = std::move(reason);
    plan.offset = node.begin;
    return false;
}

bool admit_function(const Ast& ast, NodeId id, UnitPlan& plan) {
    const Node& fn = ast.at(id);
    // CP22: `fn[async]` is admitted (a coroutine unit); methods are not.
    // CP23: `@fn[async]` is admitted too. Its body was parsed in deferred mode;
    // template-only forms become Opaque and are still refused by the script
    // runner, so the deferred template semantics are not silently changed.
    // A plain deferred `@fn` stays refused.
    if (fn.flags & kFlagMethod) return reject(plan, fn, "fn-flags");
    if ((fn.flags & kFlagDeferredBody) && !(fn.flags & kFlagAsync)) return reject(plan, fn, "fn-flags");
    if (fn.flags & kFlagAsync) plan.coroutines = true;
    if (fn.a == kNoNode || fn.b == kNoNode) return reject(plan, fn, "fn-shape");
    const std::string_view name = ast.text(ast.at(fn.a));
    // R6: a user function may take a registered native's name (it shadows the
    // native); only language syntax and the args/cmd invocation bindings stay
    // reserved. The L6 seven are ordinary public natives for admission.
#if !(defined(NIFT_L6_MUTANT) && NIFT_L6_MUTANT == 4)  // test-only: those names stay reserved
    if (reserved_name(name)) return reject(plan, fn, "fn-name-reserved");
#else
    if (reserved_name(name) || native_function_name(name)) return reject(plan, fn, "fn-name-reserved");
#endif
    if (plan.index.count(name)) return reject(plan, fn, "fn-redeclared");
    const NodeId* params = ast.list(fn);
    for (std::uint32_t k = 0; k < fn.count; ++k) {
        const Node& param = ast.at(params[k]);
        if (param.kind != NodeKind::Param || (param.flags & kFlagVariadic)) return reject(plan, param, "fn-param");
        // CP25-R: a reserved built-in name is an ordinary parameter in legacy
        // (reads and writes, every context) unless it is called in the body,
        // where legacy calls the built-in (the D-009 #3 split): refused then.
        // Language words and the VM's own special names stay refused.
        if (refused_parameter_name(ast, param, ast.at(fn.b)))
            return reject(plan, param, "param-name-reserved");
    }
    plan.functions.push_back(id);
    plan.index.emplace(name, static_cast<std::uint16_t>(plan.functions.size()));
    return true;
}

// Direct calls by name of the unit's functions inside `node` (any depth).
void direct_callees(const Ast& ast, NodeId node, const UnitPlan& plan, std::vector<std::size_t>& out) {
    std::vector<NodeId> stack{node};
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        if (id == kNoNode) continue;
        const Node& n = ast.at(id);
        if (n.kind == NodeKind::Call && n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident) {
            const auto fn = plan.index.find(ast.text(ast.at(n.a)));
            if (fn != plan.index.end()) out.push_back(fn->second - 1u);
        }
        for (NodeId child : {n.a, n.b, n.c}) stack.push_back(child);
        const NodeId* list = ast.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) stack.push_back(list[k]);
    }
}

// CP12 phase B: legacy registers a function when its declaration statement
// runs, so a call that can run before then reaches no function (or another
// callable of that name). Calls are bound at compile time, which is exact
// when no top-level statement before a declaration can reach that function,
// directly or through other functions; a unit where one can is refused
// (`fn-called-before-declaration`, at the statement). Conservative: every
// call in the statement counts, executed or not.
bool check_declaration_order(const Ast& ast, NodeId root, UnitPlan& plan, const std::vector<std::uint32_t>& position,
                             const std::unordered_set<std::string>* existing) {
    const std::size_t n = plan.functions.size();
    std::vector<std::vector<std::size_t>> edges(n);
    for (std::size_t f = 0; f < n; ++f) direct_callees(ast, ast.at(plan.functions[f]).b, plan, edges[f]);
    const Node& program = ast.at(root);
    const NodeId* statements = ast.list(program);
    for (std::uint32_t k = 0; k < program.count; ++k) {
        if (ast.at(statements[k]).kind == NodeKind::FnDecl) continue;
        std::vector<std::size_t> work;
        direct_callees(ast, statements[k], plan, work);
        std::vector<char> seen(n, 0);
        while (!work.empty()) {
            const std::size_t f = work.back();
            work.pop_back();
            if (seen[f]) continue;
            seen[f] = 1;
            const auto name = ast.text(ast.at(ast.at(plan.functions[f]).a));
            if (position[f] > k && (!existing || !existing->count(std::string(name))))
                return reject(plan, ast.at(statements[k]), "fn-called-before-declaration");
            for (std::size_t g : edges[f]) work.push_back(g);
        }
    }
    return true;
}

// R6/CP22: whether a `thread(…)` call really is the spawn construct depends
// on the call site, not on a name anywhere in the unit. `thread` resolves to a
// user function (plan.index), else to a binding visible before/at the call,
// else to the built-in. The same declaration-order rule decides whether a
// zero-argument map/set/stack call constructs a collection. Declarations enter
// scope after their initialiser, so `thread := thread(work)` still spawns.
class CallTierScan {
public:
    CallTierScan(const Ast& ast, const UnitPlan& plan) : ast_(ast), plan_(plan) {}
    void run(NodeId root) { scan(root); }
    bool coroutines = false;
    bool collections = false;

private:
    bool shadowed(std::string_view name) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope)
            if (scope->count(name)) return true;
        return false;
    }
    bool builtin_tier(std::string_view name) const {
        return !plan_.index.count(name) && !shadowed(name);
    }
    void add_params(const Node& fn) {
        const NodeId* params = ast_.list(fn);
        for (std::uint32_t k = 0; k < fn.count; ++k) {
            const Node& param = ast_.at(params[k]);
            if (param.kind == NodeKind::Param) scopes_.back().insert(ast_.text(param));
        }
    }
    void scan_children(const Node& n) {
        scan(n.a); scan(n.b); scan(n.c);
        const NodeId* list = ast_.list(n);
        for (std::uint32_t k = 0; k < n.count; ++k) scan(list[k]);
    }
    void scan_function(const Node& fn) {
        scopes_.emplace_back();
        add_params(fn);
        scan(fn.b);
        scopes_.pop_back();
    }
    void scan_for(const Node& n) {
        const Node& header = ast_.at(n.a);
        if (header.kind == NodeKind::ForBinding) {
            scan(header.a);
            scopes_.emplace_back();
            const NodeId* names = ast_.list(header);
            for (std::uint32_t k = 0; k < header.count; ++k) scopes_.back().insert(ast_.text(ast_.at(names[k])));
            scan(n.b);
            scopes_.pop_back();
        } else {
            scan(n.a);
            scan(n.b);
        }
    }
    void scan_try(const Node& n) {
        scan(n.a);
        scopes_.emplace_back();
        if (n.b != kNoNode && ast_.at(n.b).kind == NodeKind::Ident) scopes_.back().insert(ast_.text(ast_.at(n.b)));
        scan(n.c);
        scopes_.pop_back();
    }
    void scan(NodeId id) {
        if (id == kNoNode) return;
        const Node& n = ast_.at(id);
        switch (n.kind) {
            case NodeKind::Program: case NodeKind::Block: {
                scopes_.emplace_back();
                const NodeId* statements = ast_.list(n);
                for (std::uint32_t k = 0; k < n.count; ++k) scan(statements[k]);
                scopes_.pop_back();
                return;
            }
            case NodeKind::Declare: {
                scan(n.b);  // the initialiser runs before the name is declared
                if (n.a != kNoNode && ast_.at(n.a).kind == NodeKind::Ident)
                    scopes_.back().insert(ast_.text(ast_.at(n.a)));
                return;
            }
            case NodeKind::FnDecl: scan_function(n); return;
            case NodeKind::StructDecl: {
                const NodeId* members = ast_.list(n);
                for (std::uint32_t k = 0; k < n.count; ++k)
                    if (ast_.at(members[k]).kind == NodeKind::FnDecl) scan_function(ast_.at(members[k]));
                return;
            }
            case NodeKind::For: scan_for(n); return;
            case NodeKind::Try: scan_try(n); return;
            case NodeKind::Lambda: {
                if (n.flags & kFlagAsync) coroutines = true;
                scopes_.emplace_back();
                add_params(n);
                scan(n.b);
                scopes_.pop_back();
                return;
            }
            case NodeKind::Call: {
                if (n.a != kNoNode && ast_.at(n.a).kind == NodeKind::Ident) {
                    const std::string_view name = ast_.text(ast_.at(n.a));
                    if (builtin_tier(name)) {
                        if (name == "thread") coroutines = true;  // rt-lint: allow-string-compare cold path
                        if (n.count == 0) {
                            collections = collections || name == "map";  // rt-lint: allow-string-compare cold path
                            collections = collections || name == "set";  // rt-lint: allow-string-compare cold path
                            collections = collections || name == "stack";  // rt-lint: allow-string-compare cold path
                        }
                    }
                }
                scan(n.a);  // a member/index callee can carry another call (thread(...).join())
                const NodeId* args = ast_.list(n);
                for (std::uint32_t k = 0; k < n.count; ++k) scan(args[k]);
                return;
            }
            default: scan_children(n); return;
        }
    }

    const Ast& ast_;
    const UnitPlan& plan_;
    std::vector<std::unordered_set<std::string_view>> scopes_;
};

} // namespace

UnitPlan plan_unit(const Ast& ast, NodeId root, const std::unordered_set<std::string>* existing_functions,
                   const LinkedUnit* linked) {
    UnitPlan plan;
    plan.linked = linked;
    // The for-loop/catch binding rule (rt/binding_rules.h), for units that
    // skip prevalidation: such a call is never compiled as a call of the binding.
    const BindingCallViolation binding = reserved_binding_call(ast);
    if (binding.found) {
        plan.ok = false;
        plan.reason = "binding-call-reserved";
        plan.offset = binding.offset;
        return plan;
    }
    if (const NodeId shadow = this_binding_in_struct(ast); shadow != kNoNode) {
        plan.ok = false;
        plan.reason = "struct-this-binding";
        plan.offset = ast.at(shadow).begin;
        return plan;
    }
    const Node& program = ast.at(root);
    const NodeId* statements = ast.list(program);
    bool executable_seen = false, late = false;
    std::vector<std::uint32_t> position;  // statement index of each function's declaration
    for (std::uint32_t k = 0; k < program.count; ++k) {
        const Node& node = ast.at(statements[k]);
        if (node.kind != NodeKind::FnDecl) { executable_seen = true; continue; }
        late = late || executable_seen;
        if (!admit_function(ast, statements[k], plan)) return plan;
        position.push_back(k);
    }
    // Declarations after statements: admitted when no call can run first.
    if (late && !check_declaration_order(ast, root, plan, position, existing_functions)) return plan;
    // R6/CP22: call-site/declaration-order resolution for the spawn and
    // collection-constructor tiers (see CallTierScan).
    CallTierScan calls(ast, plan);
    calls.run(root);
    plan.coroutines = plan.coroutines || calls.coroutines;
    plan.collections = plan.collections || calls.collections;
    plan.method_of.assign(plan.functions.size(), -1);
    if (!plan_structs(ast, root, plan, linked)) return plan;  // CP12b: methods appended to functions
    if (plan.functions.size() >= 0x7fff) reject(plan, program, "too-many-functions");
    if (plan.ok) plan_escaping_params(ast, root, plan);
    return plan;
}

void collect_assigned(const Ast& ast, NodeId node, std::unordered_set<std::string_view>& names) {
    if (node == kNoNode) return;
    const Node& n = ast.at(node);
    if ((n.kind == NodeKind::Assign || n.kind == NodeKind::CompoundAssign || n.kind == NodeKind::IncDec) &&
        n.a != kNoNode && ast.at(n.a).kind == NodeKind::Ident)
        names.insert(ast.text(ast.at(n.a)));
    collect_assigned(ast, n.a, names);
    collect_assigned(ast, n.b, names);
    collect_assigned(ast, n.c, names);
    const NodeId* list = ast.list(n);
    for (std::uint32_t k = 0; k < n.count; ++k) collect_assigned(ast, list[k], names);
}

} // namespace nift::rt
