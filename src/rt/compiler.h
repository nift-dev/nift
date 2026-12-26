#pragma once
// Compiler from the CP10 AST to Runtime 2.0 register bytecode (CP11).
//
// The compilation unit is the whole script (D-001): either every function and
// the top-level program compile, or nothing does and the script runs on the
// legacy engine unchanged. `reason` names the first construct that prevented
// compilation (reported by NIFT_VM_STATS) and `offset` its source position.
#include "rt/ast.h"
#include "rt/proto.h"
#include "rt/session_definition.h"
#include "rt/session_callable.h"
#include <unordered_set>
#include <unordered_map>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nift::rt {
namespace infer_detail { struct Ty; }
struct LinkedUnit;

struct CompileResult {
    std::unique_ptr<Program> program;  // null when the unit must fall back
    std::string reason;
    std::uint32_t offset = 0;
    // True only when `offset` is the position the refusal was recorded at
    // (a node, a parse error); false for a limit or a whole-unit refusal,
    // whose offset is then just the unit's start (never shown as a position).
    bool positioned = false;
    // Slot 3: sites compiled to a deferred raise (reason, offset); classify-all lists them as `deferred:<reason>`.
    std::vector<std::pair<std::string, std::uint32_t>> deferred;
    // R8: schemas whose StructRegister instruction this unit emits, with the
    // source offset the declaration executes at and its descriptor version.
    struct StructSite { std::string name; std::uint32_t begin = 0; std::uint64_t version = 0;
                        std::shared_ptr<const StructType> type; };
    std::vector<StructSite> struct_registrations;
};

// Slot 3 (rt/compiler_deferred.h): a unit's deferred sites (reason, offset), its name-scan results and the
// return statement whose value is compiling.
struct DeferredSites {
    std::vector<std::pair<std::string, std::uint32_t>> sites;
    std::unordered_map<std::string_view, bool> unbound;
    std::uint32_t return_statement = 0;
};

// `root` must be the Program node of a successful parse_script.
// Analysis limits (tests lower them to exercise the refusal).
struct SessionSymbol {
    std::string name, struct_name;
    std::shared_ptr<const SessionDefinition> definition, struct_definition;
    std::shared_ptr<const infer_detail::Ty> structure;
    std::shared_ptr<const SessionCallableShape> callable_shape;
    std::uint64_t identity = 0;
    std::uint16_t slot = 0, arity = 0;
    // R4: an injected-expression environment can alias a caller's live plain
    // global slot (a value register, not a cell). Normal published session
    // symbols leave this false and use slot + 1 for their binding type.
    std::uint16_t type_slot = 0xffff;
    // KindSets (32 bits: D-NEXT-refsem's kKindStruct is bit 23; review round 2
    // found these 16-bit fields truncating it, so an instance binding came back
    // as a string in the next session statement).
    std::uint32_t kinds = 0, returns = 0, contract = 0;
    bool callable = false, const_array = false, defined = true, readonly = false;
    bool plain_global = false, const_scalar = false;
    // R4: a live caller callable supplied to an injected expression. It is a
    // runtime value with no session definition/proof template; calls use its
    // own code and runtime arity instead of session history proofs.
    bool injected_callable = false;
    // A `fn` declaration, as opposed to a value Declare that happens to hold
    // a callable. Struct and function declarations keep their name conflict.
    bool function_decl = false;
    bool untracked_callables = false;
    // A script invocation binding (`cmd`, `args`; rt/session_invocation.h).
    bool invocation = false;
    std::vector<std::uint32_t> params;   // KindSets
    std::vector<std::uint16_t> param_types;
    // B5 (U6, b5-refsem.md section 3): set when the last published statement proved the value
    // private (an array or object no other binding, capture, struct field or earlier value can
    // reach): its structure then, every part materialized. The next statement gives the value its
    // own site class with these contents; null: the value is in the session heap.
    std::shared_ptr<const infer_detail::Ty> heap_contents;
};
// The script invocation bindings legacy installs for every program and
// session (`cmd`: the script name, `args`: its arguments; readonly, `args` a
// const array). One description (rt/session_invocation.h) for both owners: a
// session keeps the values in its namespace cells; a script unit's main frame
// keeps them as globals set before its first statement.
struct InvocationBinding {
    SessionSymbol symbol;
    Value value;
    std::int64_t type = 0;  // the binding type (legacy's, of the value)
    // The target of the entry script's own top-level `name := …` replacing the
    // binding in the unit being compiled (locate_invocation_shadows), or kNoNode.
    NodeId shadow = kNoNode;
};
// B3: the descriptor of a session struct's current schema version. While its
// declaring statement compiles, `definition` is null; publication
// (bind_session_struct_types) sets it to the published SessionDefinition.
struct SessionStructType {
    std::shared_ptr<const SessionDefinition> definition;
    std::shared_ptr<const StructType> type;
};
struct SessionCompileContext {
    std::vector<SessionSymbol> symbols;
    std::unordered_map<std::string, SessionStructType> struct_types;  // B3, by struct name
    // B3 (review H1): every presentation method name (stringify, prettify,
    // highlight; public, no parameters) any struct schema of this session has
    // declared, in any statement. Never shrinks: an instance of a replaced
    // schema may still be reachable (UnitCompiler::presentation_dispatch).
    std::unordered_set<std::string> presentation_methods;
    std::unordered_map<std::string, std::shared_ptr<const SessionDefinition>> structures;
    std::unordered_set<std::string> imported_functions, phased_functions, inactive_imports, reserved_rebindings;
    std::unordered_map<const SessionDefinition*, std::string> named_templates;
    std::unordered_map<std::string, std::shared_ptr<const SessionDefinition>> schema_templates;
    // R8: descriptor/definition versions published by actual execution, kept
    // across session inputs so a failed redefinition can restore the old one.
    std::unordered_map<std::uint64_t, std::shared_ptr<const SessionDefinition>> struct_definition_versions;
    std::unordered_map<std::uint64_t, std::shared_ptr<const StructType>> struct_type_versions;
    // Names a session has ever declared as schemas (including a declaration
    // that failed before executing): calls still lower to the runtime
    // registration check, whose fallback is the ordinary lexical value.
    std::unordered_set<std::string> struct_names;
    // R8: method names declared by any session schema (for runtime dispatch on
    // a receiver whose instance kind is not statically proven).
    std::unordered_set<std::string> struct_method_names;
    std::unordered_map<std::string, NodeId> declarations;
    std::unordered_map<std::string, NodeId> lambda_templates;
    std::unordered_map<const SessionDefinition*, NodeId> callable_templates;
    std::unordered_map<NodeId, std::shared_ptr<const SessionCallableShape>> capture_callable_seeds;
    std::unordered_map<NodeId, std::shared_ptr<const infer_detail::Ty>> capture_seeds, capture_contracts;
    std::unordered_map<NodeId, std::shared_ptr<const infer_detail::Ty>> parameter_seeds;
    std::unordered_map<NodeId, std::vector<SessionCaptureLocation>> capture_locations;
    std::unordered_map<NodeId, NodeId> capture_initializers;
    std::unordered_map<std::string, SessionCaptureLocation> global_locations;
    std::unordered_map<std::uint64_t, std::shared_ptr<const infer_detail::Ty>> call_result_seeds;
    std::unordered_set<std::uint64_t> opaque_call_seeds;
    std::unordered_set<NodeId> const_captures;
    std::unordered_set<NodeId> template_wrappers;  // synthetic, never executed named bodies
    std::unordered_map<NodeId, std::shared_ptr<const SessionDefinition>> template_definitions;
    std::shared_ptr<const std::string> source_owner;
    std::uint32_t unit_begin = 0;  // generated retained definitions precede the current unit
    std::uint16_t slots = 0;
    bool inspect_tail = false, coherent_recompile = false;
    // R4 live injected environment: ordinary caller callables use CallValue
    // (the persistent scheduler is not the caller of this synthetic unit).
    bool live_environment = false;
    // B5 (U6, b5-refsem.md section 3): every kind the contents of an array or object made by an
    // earlier statement may hold, at any depth (monotone: published statements only add to it).
    // Each unit's analysis reads every earlier value's contents as this union (Inference::heap_site_).
    std::shared_ptr<const infer_detail::Ty> heap, heap_objects;  // earlier arrays' elements, objects' members
};
struct CompileLimits {
    SessionCompileContext* session = nullptr;  // private compile transaction, never the live namespace
    // A script unit's invocation bindings (never with `session`, whose
    // namespace already holds them). Null: none (eval, embedders, tests).
    const std::vector<InvocationBinding>* invocation = nullptr;
    std::size_t kind_walks = 0;  // infer_unit_kinds max_walks (0: automatic)
    // CP12b modules (rt/module_link.h): names declared outside functions in
    // imported modules. A user-call argument path rooted at one is refused
    // (`path-in-call-argument:imported`; records20k's stage 4 lift).
    std::vector<std::string_view> module_names;
    // CP24 template variable slots: names visible to this template unit resolved
    // through captured shared globals (GetGlobal/SetGlobal -> VmOptions).
    const std::unordered_map<std::string, std::uint16_t>* template_variables = nullptr;
    // CP22 `coro-module`: refuse every coroutine unit outright. Set by
    // cooperative_switches for a linked unit under the cooperative model only;
    // under the parallel model `link` admits linked coroutine units
    // (rt/compiler_coro_module.h: `coro-module-init-task`, `coro-module-capture`).
    bool linked = false;
    const LinkedUnit* link = nullptr;  // the unit's module link (rt/module_link.h), when it has one
    // CP22: compile `thread(f, …)` as a cooperative VM task. Off by default:
    // legacy threads execute in parallel, and until the owner decides the
    // execution model a unit calling thread() is refused (`callable:thread`).
    bool cooperative_threads = false;
    // CP23: the default execution model admits parallel async/thread() tasks
    // and skips the cooperative-only admission rules. NIFT_VM_COOPERATIVE_THREADS=1
    // turns this off (script_runner), preserving the CP22 deterministic path.
    bool parallel_tasks = false;
    // CP22, non-contractual test switch: admit programs that observe scheduling
    // (record §12.1 A5) so VM-only scheduler tests can run. Off by default.
    bool cooperative_observe = false;
};

CompileResult compile_unit(const Ast& ast, NodeId root, const CompileLimits& limits = CompileLimits());

// Compile one parsed expression as an owned-result unit. Adds synthetic
// Program/Return nodes to the arena, preserving every source byte offset.
// Execute with VmOptions::return_value; ordinary script returns are unchanged.
// Front ends must enforce their own admissible result/serialization surface.
CompileResult compile_expression_unit(Ast& ast, NodeId expression);
NodeId make_eval_program(Ast& ast, NodeId expression);
CompileResult compile_eval_program(const Ast& ast, NodeId program, const CompileLimits& limits = CompileLimits());

} // namespace nift::rt
