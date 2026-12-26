#pragma once
// Name resolution for the Runtime 2.0 compiler (CP11): lexical block scopes
// mapping local names to registers, the unit's function table, and the
// unit-level admission rules for functions (D-001 whole-unit fallback).
//
// CP11 resolves only names that are lexically visible: parameters and locals
// of the enclosing function (or top-level program) and top-level `fn`
// declarations. Legacy resolves free names in a function through the
// caller's scopes at run time (semantics.md "Free names"); a unit that needs
// that (GETDYN, CP12) is not compiled.
#include "rt/ast.h"
#include "rt/value.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nift::rt {

struct LinkedUnit;

struct Binding {
    std::string session_name;  // compiler-only diagnostic name for a stable session cell
    // Loop reads use the source location until explicit reassignment. The
    // per-iteration cache is a separate slot (indexed selector writes use it).
    // Captures copy the live descriptor or share the detached/held slot; they
    // do not infer value-vs-alias behavior from scalar/aggregate kinds.
    NodeId decl_node = kNoNode;
    std::uint16_t reg = 0;
    std::uint16_t type_reg = 0;
    bool typed = false;  // has a binding-type register (only bindings that are ever assigned)
    // CP12 review round 2: the inferred kinds of the declaring value (or the
    // parameter's arguments) and whether the declaring text may give the
    // binding type double; 0xff = unknown.
    std::uint32_t decl_kinds = 0x7ff;  // CP12 KindSet (widened for CP23 shared kinds)
    bool string_literal_initializer = false;
    bool decl_text_double = false;  // the declaring text is always typed double
    bool decl_may_double = false;   // ... or may be (a binding it names may be double)
    // CP12b globals: a top-level binding a function reaches as a free name
    // (rt/globals.h); `reg`/`type_reg` are then main's frame slots, which
    // functions read and write with GetGlobal/SetGlobal (main's frame is at
    // stack base 0).
    bool global = false;
    // CP24 template units: a shared template-variable slot (GetGlobal/SetGlobal
    // through VmOptions::template_globals; no per-program binding type check).
    bool template_variable = false;
    // CP12C closures: a captured local/parameter lives in a Cell; a lambda
    // binding is an upvalue (index into the running closure's cells).
    bool cell = false;
    bool upvalue = false;
    bool const_array = false;  // CP14B narrow array const admission
    bool const_scalar = false;  // CP25: `const`/`immut` scalar: every write is legacy's fatal Error
    bool readonly = false;  // CP13B: a catch binding (body-scoped, never assigned)
    bool invocation = false;  // a script invocation binding (`cmd`, `args`), session or script
    std::uint16_t cell_reg = 0;
    std::uint16_t upvalue_index = 0;
    bool loop_binding = false;
    // R3: the declaration's initializer is an expression (computed, a binding
    // reference, a call, an aggregate, ...), not a plain literal. Such a local
    // uses ordinary runtime binding checks for later assignments.
    bool decl_from_expression = false;
    // A named iterable's slot is boxed only if an escaping selector needs it.
    // This internal owner does not imply mutation through a user closure.
    bool selector_root_only = false;
    bool location_source = false;
    bool indexed_alias = false;
    bool forward_indexed_alias = false;
    // CP12b structs: an instance of UnitPlan::structs[struct_id] (-1: none).
    // R8: struct_static marks a construction whose descriptor version this
    // unit proved; a dynamic construction (schema order) keeps it false and
    // method dispatch goes through the instance's descriptor version.
    int struct_id = -1;
    bool struct_static = false;
};

// D-062 (owner, 2026-10-31): a write to an invocation binding (`args = …`,
// `cmd = …`, an element, compound or increment) is a program error rejected
// before execution, `invocation-assign:<name>`; otherwise `other`.
inline std::string write_refusal(const Binding* b, std::string_view name, const char* other) {
    return b && b->invocation ? "invocation-assign:" + std::string(name) : std::string(other);
}

class Scopes {
public:
    void push() { scopes_.emplace_back(); }
    void pop() { scopes_.pop_back(); }
    // False when `name` is already declared in the innermost scope.
    bool declare(std::string_view name, const Binding& binding);
    bool declared_here(std::string_view name) const;
    const Binding* find(std::string_view name) const;
    bool update(std::string_view name, const Binding& binding);
    // Visible bindings in declaration order (outer scopes first; a later
    // entry with the same name shadows an earlier one).
    void all(std::vector<std::pair<std::string_view, Binding>>& out) const {
        for (const auto& scope : scopes_)
            for (const auto& entry : scope) out.push_back(entry);
    }
    bool empty() const { return scopes_.empty(); }

private:
    std::vector<std::vector<std::pair<std::string_view, Binding>>> scopes_;
};

// CP12b structs (rt/structs.h): a top-level `struct (Name) { ... }`.
struct StructFieldInfo {
    std::string_view name;
    NodeId node = kNoNode;  // the StructField
    bool priv = false;
    Value value;            // the initialiser (a constant)
    std::int64_t type = 0;  // the field's binding type (legacy's, from the initialiser)
};
struct StructMethodInfo {
    std::string_view name;
    bool priv = false;
    std::size_t function = 0;  // index into UnitPlan::functions
    std::uint32_t params = 0;  // its parameter count (B3: presentation_override)
};
struct StructInfo {
    std::string_view name;
    NodeId decl = kNoNode;
    std::vector<StructFieldInfo> fields;
    std::vector<StructMethodInfo> methods;
    int ctor = -1;  // index into methods of the constructor (named like the struct)
    const StructFieldInfo* field(std::string_view n) const {
        for (const auto& f : fields) if (f.name == n) return &f;
        return nullptr;
    }
    const StructMethodInfo* method(std::string_view n) const {
        for (const auto& m : methods) if (m.name == n) return &m;
        return nullptr;
    }
};

// B3 (owner ruling, b3-structs.md): the struct's own method that an explicit
// `.stringify()` / `.prettify()` / `.highlight()` with `argc` arguments runs: a
// declared method of that name taking no parameters, when argc is 0. Null
// when the call is not a zero-argument presentation call, or when the struct
// declares no such method: the presentation built-in then renders the
// instance (a method with parameters is not a presentation method). A
// private method is a user method only through `this` (`inside`, review L3):
// from outside it is not callable, so the built-in renders (legacy parity).
const StructMethodInfo* presentation_override(const StructInfo& s, std::string_view name, std::uint32_t argc,
                                              bool inside = false);
bool presentation_name(std::string_view name);  // stringify, prettify, highlight
// The explicit call `receiver.name(argc arguments)` on an instance of `s`
// binds the presentation built-in (a presentation name, no arguments, and no
// presentation_override; `inside`: the receiver is the enclosing struct's
// `this`, which reaches a private method; B4 N3: decided by the resolver, not
// by the receiver's text, so a binding named `this` outside a struct is not).
bool presentation_builtin_binds(const StructInfo& s, std::string_view name, std::uint32_t argc, bool inside);

struct UnitPlan {
    const LinkedUnit* linked = nullptr;  // source ownership during compilation
    bool ok = true;
    std::string reason;
    std::uint32_t offset = 0;
    std::vector<NodeId> functions;                           // FnDecl nodes, proto index = position + 1
    std::unordered_map<std::string_view, std::uint16_t> index;  // function name -> proto index
    // escaping[f][k]: parameter k of functions[f] may be mutated or rebound
    // through (alias.h); filled by plan_unit, empty when no call passes a place.
    std::vector<std::vector<bool>> escaping;
    // CP12b structs: the unit's structs; their methods are functions too
    // (after the top-level ones, not in `index`): method_of[f] is the struct
    // of functions[f], -1 for a top-level function.
    std::vector<StructInfo> structs;
    std::unordered_map<std::string_view, std::size_t> struct_index;
    std::vector<int> method_of;
    bool is_method(std::size_t f) const { return f < method_of.size() && method_of[f] >= 0; }
    // CP22: the unit declares an async function or contains an async lambda
    // (a coroutine unit: Spawn/CallValueAny/Await/Sleep/Yield are emitted).
    bool coroutines = false;
    // D-063: the unit constructs a map, set or stack (`map()`, `set()`,
    // `stack()`). The unit is closed (threads and modules included; session
    // bindings never carry one across statements), so without a constructor
    // no value of the unit is or holds a collection.
    bool collections = false;
};

// Collects the top-level functions of `root` (a Program) and checks the
// admission rules for them. A declaration may follow statements (CP12 phase
// B) when no earlier top-level statement can reach that function through
// calls (else `fn-called-before-declaration`): legacy registers a function
// when its declaration runs, and compile-time binding is exact then.
UnitPlan plan_unit(const Ast& ast, NodeId root,
                   const std::unordered_set<std::string>* existing_functions = nullptr,
                   const LinkedUnit* linked = nullptr);

// Every name that is the target of `=`, a compound assignment or `++`/`--`
// anywhere inside the statements of `node`.
void collect_assigned(const Ast& ast, NodeId node, std::unordered_set<std::string_view>& names);

} // namespace nift::rt
