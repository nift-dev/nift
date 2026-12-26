#pragma once
// UnitCompiler expression/statement declarations.
#include "rt/ast.h"
#include "rt/compiler.h"
#include "rt/compiler_lambda_task.h"
#include "rt/compiler_struct_registration.h"
#include "rt/codegen.h"
#include "rt/compiler_order_guard.h"
#include "rt/globals.h"
#include "rt/natives/builtin.h"
#include "rt/infer.h"
#include "rt/resolver.h"
#include "rt/text_type.h"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
namespace nift::rt { struct PreparedRefusal; }
namespace nift::rt::detail {
class UnitCompiler {
public:
    UnitCompiler(const Ast& ast, NodeId root, const UnitPlan& plan, const UnitKinds& kinds,
                 const PreparedRefusal& prepared, const GlobalPlan* globals = nullptr);
    bool compile_program(NodeId root, Program& program);
    const std::string& reason() const { return reason_; }
    std::uint32_t offset() const { return offset_; } bool positioned() const { return positioned_; }
    bool unknown_hit() const { return unknown_hit_; } const DeferredSites& deferred() const { return deferred_; }
    const std::vector<CompileResult::StructSite>& struct_registrations() const { return struct_registration_sites_; }
    void probe_unknown() { probe_ = true; }
    void set_session(SessionCompileContext* session, const std::vector<InvocationBinding>* invocation = nullptr);
    void expression_result() { expression_result_ = true; }
    void set_parallel_tasks(bool enabled) { parallel_tasks_ = enabled; }
    void set_module_names(const std::vector<std::string_view>* names) { module_names_ = names; }
    void set_template_variables(const std::unordered_map<std::string, std::uint16_t>* variables) { template_variables_ = variables; }
private: SessionCompileContext* session_ = nullptr;
    const std::unordered_map<std::string, std::uint16_t>* template_variables_ = nullptr; const std::vector<InvocationBinding>* invocation_ = nullptr;
    std::unordered_set<NodeId> invocation_shadows_;  // top-level `args := …` targets (rt/compiler_invocation.h)
    std::unordered_map<std::string, Binding> session_bindings_;
    mutable std::unordered_map<std::string, Binding> template_bindings_;
    bool session_function(NodeId id); bool session_admit(); bool invocation_prologue(); bool invocation_write(NodeId);
    bool session_render(NodeId id);
    bool session_order_call_types(const Node&, NodeId, std::uint16_t, bool&);
    bool session_call_types(const Node& node, NodeId callee, std::uint16_t base);
    bool session_publish(std::string_view name, const Binding& binding);
    bool expression_result_ = false, variadic_parameters_ = false;
    struct Loop {
        std::size_t start = 0;
        std::vector<std::size_t> breaks;
        std::vector<std::size_t> continues;  // patched after the body (For) or to start (While)
        std::size_t try_depth = 0;           // CP13B: try scopes active at loop entry
    };
public:
private:
    bool compile_main(NodeId program, std::unique_ptr<Proto>& out);
    bool compile_function(std::size_t f, std::unique_ptr<Proto>& out); void compute_may_double();
    bool begin(std::string name, NodeId body, const std::unordered_set<std::string_view>* assigned = nullptr);
    const TextType& text_type_at(NodeId id) const;
    bool finish(std::unique_ptr<Proto>& out); bool statements(const Node& block); bool statement(NodeId id);
    bool command_or_stream_extraction(const Node& node);
    bool read_val_with_environment(const Node&, const natives::BuiltinSpec&, NodeId, std::uint16_t, bool);
    bool inject_with_environment(const Node&, const natives::BuiltinSpec&, std::uint16_t);  // R4
    bool inject_live_environment(const Node&, std::uint16_t, std::uint16_t, std::uint16_t, std::uint16_t);
    bool inject_snapshot_environment(const Node&, std::uint16_t, std::uint16_t, std::uint16_t, std::uint16_t);
    bool inject_named_callables(std::uint16_t, const std::unordered_map<std::string_view, Binding>&);
    bool stream_expression(const Node& node, std::uint16_t dst);
    bool declare(const Node& node);
    bool assignment_expr(const Node& node, std::uint16_t dst);
    void assignment_value(std::uint16_t dst, std::uint16_t operand);  // P1: a register or a constant operand
    bool assign(const Node& node, const std::uint16_t* result = nullptr);
    bool compound_assign(const Node& node); friend struct ElementPath;  // checkpoint 1 (compiler_element_path.cpp)
    bool inc_dec(const Node& node); bool if_chain(const Node& node);
    KindSet guarded_kind(NodeId id) const; std::pair<NodeId, KindSet> guarded_conversion(const Node& node) const;
    bool type_test_guard(const Node& condition, NodeId& source, KindSet& kind) const;
    bool type_call_guard(const Node& condition, NodeId& source, KindSet& kind) const;
    bool type_call_positive_guard(const Node& condition, NodeId& source, KindSet& kind) const;
    bool block_exits(const Node& body) const;
    bool null_test_guard(const Node& condition, NodeId& source, KindSet& kind) const;
    std::vector<NodeId> guarded_return_reads(const Node& node) const;
    std::vector<NodeId> guarded_object_reads_; std::vector<std::pair<NodeId, KindSet>> guarded_conversions_;
    bool while_loop(const Node& node);
    bool try_statement(const Node& node); bool throw_statement(const Node& node);
    bool collection_failure(const Node&,std::uint16_t,std::string);
    int collection_method_call(const Node&,std::uint16_t);
    bool collection_call(const Node& node, std::uint16_t dst, int method);
    bool comparator_sort(const Node& node, std::uint16_t dst, const Binding& binding);
    bool array_mutation(const Node& node, std::uint16_t dst, int method);
    int keyed_method_call(const Node& node, std::uint16_t dst);
    bool keyed_mutation(const Node& node, std::uint16_t dst, int method);
    bool keyed_read_call(const Node& node, std::uint16_t dst, int method);
    bool keyed_key_ok(const Node& node, int method);
    bool key_kinds_ok(NodeId key);  // D-NEXT-refsem #6
    bool keyed_mutator_call(const Node& node);
    bool unit_makes_collections() const { return plan_.collections || !plan_.structs.empty(); }  // D-063 tagged
    bool collection_inspection_ok(const Node& node, const natives::BuiltinSpec& spec, NodeId receiver);
    bool error_new(const Node& node, std::uint16_t dst);
    bool error_method_call(const Node& node, std::uint16_t dst, std::string_view name, NodeId receiver);
    bool error_member_access(const Node& node, std::uint16_t dst, NodeId receiver);
    // CP22 coroutine units: Call/Spawn, future type/sleep, done/status, await (-1 handled, 0 refused).
    OpCode call_opcode(std::size_t f) const;
    int coro_call(const Node& node, std::string_view name, const natives::BuiltinSpec* builtin, std::uint16_t dst);
    int future_method(const Node& node, std::uint16_t dst);
    bool thread_call(const Node& node, std::string_view name, std::uint16_t dst);  // CP22, else `callable:<name>`
    bool await_expr(const Node& node, std::uint16_t dst);
    struct ForState;
    bool for_loop(const Node& node);
    bool for_setup(ForState& state, const Node& node);
    bool for_prepare_bindings(ForState& state, const Node& node);
    bool for_step(ForState& state); bool for_emit_body(ForState& state); bool for_finish(ForState& state);
    bool for_read_source(const Binding& b, std::uint16_t& reg, bool& temp_owned);
    bool for_source_binding(const Node& iterable, const Binding*& binding) const;
    bool for_body_reads(const Node& body, std::string_view name, std::uint32_t& first_offset) const;
    bool for_body_writes(const Node& body, std::string_view name) const;
    bool for_body_captures(const Node& body, std::string_view name) const;
    bool for_source_may_shrink(const Node& body, const Binding* place, std::string_view name,
                               std::string_view captured_element, bool snapshot_callback) const;
    bool for_declare_binding(std::string_view name, const Node& at, bool captured, KindSet decl_kinds,
                             Binding& binding);
    bool for_bind_value(const Binding& binding, std::uint16_t value, std::uint16_t type_reg, bool first,
                        std::uint16_t flag);
    bool for_emit_loop_metadata(const Binding& binding, std::uint16_t index, std::uint16_t count);
    bool for_clear_register(std::uint16_t reg); bool return_statement(const Node& node);
    bool assign_value(const Node& node, const Binding& b);
    bool compound_op(const Node& node, const Binding& b);
    bool computed_element_store(const Node& node, const Node& target, const std::uint16_t* result);
    int open_method_call(const Node& node, const Node& callee, std::string_view name, std::uint16_t dst);
    bool compound_snapshot(const Node& node, const Binding& b);
    bool atomic_update(const Node& node, const Binding& b, std::uint16_t dst, bool expression);
    bool atomic_store(const Node& node, const Binding& b);
    bool atomic_read(NodeId id, std::uint16_t source, std::uint16_t& dst);
    bool loop_jump(const Node& node);
    bool expression_statement(const Node& node); bool task_expression_statement(const Node& node, const Node& expr);
    const Node* indexed_identity_argument(const Node& call, std::uint16_t& function, bool forward = false) const;
    bool indexed_aggregate_path(const Node& path) const;
    bool stable_indexed_root(NodeId binding, const Node& path, bool stable_members = false,
                             bool direct = false) const;
    bool observed_array_alias(NodeId binding, bool rebind, bool forward = false,
                              bool members = false, bool indexed_writes = false) const;
    const Node* indexed_return(std::uint16_t function) const;
    bool emit_indexed_location(const Node& path, const Binding& root, std::uint16_t result, std::uint32_t offset);
    bool emit_indexed_identity(const Node& call, const Node& path, std::uint16_t function, std::uint16_t result);
    bool indexed_call_value(const Node& node, std::uint16_t function, std::uint16_t dst);
    void prepare_indexed_roots();
    int declare_indexed_alias(const Node& node);
    bool new_binding(std::string_view name, const Node& at, std::uint16_t& reg, Binding& binding);
    std::size_t emit_binding_read(OpCode op, std::uint16_t dst, std::uint16_t source);
    bool read_binding(const Binding& b, std::uint16_t& reg);
    bool binding_cell(const Binding& b, std::uint16_t& reg);
    bool indexed_binding(const Binding& b, std::uint16_t& reg);
    bool store_indexed_binding(const Binding& b, std::uint16_t value);
    bool store_binding(const Binding& b, std::uint16_t value, std::uint16_t text_type);
    bool expr_to(NodeId id, std::uint16_t dst); bool expr_any(NodeId id, std::uint16_t& operand);
    bool reg_any(NodeId id, std::uint16_t& reg);
    bool constant_of(const Node& node, Value& value, bool& is_constant);
    // CP15B: lower an interpolated String node into existing string operations.
    bool interpolation(const Node& node, std::uint16_t dst);
    // Conservative local scalar proof for interpolation parts (kKindUnknown: not proven).
    KindSet interpolation_kind_impl(NodeId id, std::unordered_set<std::size_t>& active,
                                         bool literal_only) const;
    KindSet interpolation_kind(NodeId id, std::unordered_set<std::size_t>& active) const;
    KindSet interpolation_literal_kind(NodeId id) const;
    KindSet interpolation_function_kind(std::size_t f, std::unordered_set<std::size_t>& active) const;
    void collect_returns(NodeId id, std::vector<NodeId>& out) const;
    bool binary(const Node& node, std::uint16_t dst);
    bool logical(const Node& node, std::uint16_t dst);
    int guarded_string_contains(const Node& node, std::uint16_t dst);
    bool coalesce(const Node& node, std::uint16_t dst); bool ternary(const Node& node, std::uint16_t dst);
    bool unary(const Node& node, std::uint16_t dst); bool inc_dec_expr(const Node& node, std::uint16_t dst);
    bool call(const Node& node, std::uint16_t dst);
    int process_call(const Node& node, const Node& command, NodeId output, std::uint16_t dst);
    int process_command_call(const Node& node, std::uint16_t dst);
    int process_pipeline(const Node& node, std::uint16_t dst);
    int imported_data_call(const Node& node, std::uint16_t dst);
    bool call_value(const Node& node, NodeId callee, bool member, std::uint16_t dst);
    bool method_call(const Node& node, std::uint16_t dst); bool method_call_body(const Node& node, std::uint16_t dst);
    bool length_call(const Node& node, NodeId receiver_node, bool size, std::uint16_t dst);
    int session_native_call(const Node&, NodeId, std::string_view, std::uint16_t);
    int dynamic_method_call(const Node&, NodeId, std::string_view, std::uint16_t);
    bool package_method_call(const Node&, NodeId, std::string_view, std::uint16_t, bool&);
    bool builtin_arguments_ok(const Node&, const natives::BuiltinSpec&, NodeId);
    bool builtin_call(const Node& node, const natives::BuiltinSpec& spec, NodeId receiver, std::uint16_t dst,
                      bool dynamic = false);
    bool sequential_builtin_call(const Node&, const natives::BuiltinSpec&, NodeId, std::uint16_t, bool dynamic);
    bool lazy_get_call(const Node&, const natives::BuiltinSpec&, NodeId, std::uint16_t, bool dynamic);
    bool staged_paths_call(const Node&, const natives::BuiltinSpec&, std::uint16_t);
    bool native_arg_check(std::uint16_t value, std::uint16_t receiver, bool has_receiver, natives::BuiltinId id,
                          std::int32_t index, const Node& at);
    bool unobservable_argument(NodeId id);
    bool array_literal(const Node& node, std::uint16_t dst); bool object_literal(const Node& node, std::uint16_t dst);
    bool member(const Node& node, std::uint16_t dst); bool index(const Node& node, std::uint16_t dst);
    bool safe_chain(NodeId id) const; bool lambda_value(const Node& node, std::uint16_t dst);
    bool safe_override(NodeId id, std::uint16_t& reg) const; bool local_register(const Node& node, std::uint16_t& reg);
    bool chain_root(NodeId id) const; bool chain_contains_safe(NodeId id) const;
    bool grouped_callee(const Node& callee) const;
    bool safe_short(std::uint16_t fallback, std::size_t& jump); bool expr_to_body(NodeId id, std::uint16_t dst);
    std::uint32_t collection_offset(const Node&) const;
    std::uint16_t collection_diagnostic_flags(const Node&,NodeId,bool comparator=false) const;
    bool collection_callback_shape(const Node&,NodeId,std::uint32_t argc);
    const Node* lambda_entry_duplicate(const Node& lambda) const;
    bool compile_lambda_body(const Node&,const NodeId*,bool collection_view);
    bool session_lambda_definition(const LambdaTask& task, Proto& out);
    bool session_lambda_captures(NodeId id, const Node& node, std::vector<std::string_view>& names,
                                 std::vector<bool>& loop, std::vector<bool>& readonly,
                                 std::vector<bool>& const_array);
    bool lambda_upvalues(const LambdaTask& task);
    bool compile_lambda_task(const struct LambdaTask& task, std::unique_ptr<Proto>& out, bool collection_view = false);
    void prepare_captures();
    bool captured_binding(NodeId id) const { return captured_bindings_.count(id) != 0; }
    void collect_lambda_names(NodeId id, std::vector<std::string_view>& out) const;
    NodeId node_id(const Node& node) const { return static_cast<NodeId>(&node - &ast_.at(0)); }
    bool false_jump(NodeId cond, std::vector<std::size_t>& jumps);
    bool has_call(NodeId id) const;
    bool may_rebind(NodeId id) const;
    bool retain_receiver(std::uint16_t& reg, bool own_register, NodeId operand);
    bool plain_postfix(const Node& node);
    NodeId receiver_path_root(NodeId id) const; bool grouped_receiver_root(const Node& node) const;
    bool ends_with_not(NodeId id) const;
    bool numeric_diagnostic_tree(const Node& node);
    int literal_ordering_error(const Node& expression, const Node& diagnostic, std::uint16_t dst);
    bool infix_left_ok(const Node& node);
    bool boolean_method_condition(NodeId id) const; bool comparison_chain_ok(const Node& node);
    bool element_target_ok(const Node& target);
    std::string_view type_text(const Node& node) const;
    bool text_type_of(const TextType& type, const Node& at, std::uint16_t& operand, bool allow_unbound = false);
    bool text_type_operand(NodeId value, std::uint16_t& operand);
    bool pass_param_types(std::size_t f, std::uint32_t argc, const NodeId* args, std::uint16_t base);
    // compiler_rules.cpp: legacy contexts and kind checks (CP12, D-018).
    bool loop_region() const { return loop_depth_ > 0 && !textual_statement_; }
    bool loop_reachable() const {  // CP12b: struct methods count as called from loops (conservative)
        return loop_region() || (!in_lambda_ && in_function_ &&
                                 (loop_called_[function_] || plan_.is_method(function_)));
    }
    void update_flags();
    // A binding type legacy derives from `type` may differ from the value kinds.
    bool may_double(const TextType& type, std::size_t scope) const;
    bool type_mismatch_possible(const TextType& type, KindSet kinds, std::size_t scope) const;
    // Can a binding-type assignment check fail (legacy words it differently in loop code)?
    bool binding_error_possible(const Binding& b, KindSet value) const;
    bool binding_error_certain(const Binding& b, KindSet value) const;
    // Loop-called free functions use legacy's prepared wording; loop-region code
    // is marked on its instructions and checked at run time. A reached read error
    // in a return value reports at the return statement with its return prefixes.
    bool return_error_attribution() const;
    bool loop_type_error_ambiguous() const;
    std::size_t scope_index() const { return in_function_ ? function_ : plan_.functions.size(); }
    std::uint32_t site(const Node& node) const { return node.begin; }
    std::uint32_t prepared_begin(const Node& node) const;
    std::uint32_t prepared_end(const Node& node) const;
    bool statement_preparable(const Node& node) const;
    bool loop_body_abandons_preparation(NodeId body) const;
    // OrderGuard (compiler_order_guard.cpp): the ordering context of the statement being compiled.
    OrderContext order_ctx_;
    bool order_guard(const Node& node, std::uint16_t left, std::uint16_t right); bool order_guarded(const Node&) const;
    bool kinds_within(NodeId id, KindSet allowed, const Node& at, const char* reason);
    bool argument_path(const Node& node, std::string& note);
    bool bare_argument(const Node& call, std::uint32_t k) const;
    const Node& chain_enter(const Node& node);
    bool receiver_text_wording(const Node& node, const Node& chain) const;
    bool may_fault(NodeId id) const;
    KindSet kinds(NodeId id) const;
    // Probe-mode Unknown deferral; outside the probe it records the refusal cause.
    bool unknown_defers(KindSet k) const;
    bool no_trailing_comma(const Node& node);
    bool temp(std::uint16_t& reg); bool operand_window(std::uint16_t base, std::uint32_t count);
    bool window_value(NodeId value, std::uint16_t dst);
    const Binding* find_binding(std::string_view name) const;
    const Binding* find_lambda_binding(std::string_view name) const;
    void note_global_declaration(const Node& node, const Binding& binding);
    bool propagate_global_doubles();
    bool global_read(std::uint16_t slot, std::uint16_t& reg);
    bool global_read_value(std::uint16_t slot, std::uint16_t& reg, std::string_view name);
    bool global_check_defined(std::uint16_t slot, std::string_view name);
    bool print_argument_ok(NodeId id, const Node& arg);
    // A global taken out for a compound assignment (in-place string append; never an array/object, B2).
    bool global_take(const Binding& b, std::uint16_t& reg, std::string_view name = {});
    void global_put(const Binding& b, std::uint16_t reg);
    std::size_t binding_scope(const Binding& b) const { return b.global ? plan_.functions.size() : scope_index(); }
    // CP12b structs (compiler_structs.cpp): instances are references in bindings;
    // legacy refuses field access in loop code (L42), kept by field_in_loop_code.
    bool field_in_loop_code() const;
    int current_struct() const; bool lambda_references_this(NodeId body) const;
    bool lambda_locals_free(const Node& lambda);
    const StructFieldInfo* own_field(std::string_view name) const;
    int struct_of_receiver(NodeId object, bool& is_this) const;
    int inferred_struct(NodeId id) const;
    bool receiver_value(NodeId object, std::uint16_t dst);
    bool struct_register(const Node& decl);
    bool struct_construct(const Node& call, int s, std::uint16_t reg);
    bool struct_initializer(const Node& init, std::string_view init_name, int schema,
                            std::uint16_t reg, Binding& binding);
    bool struct_dynamic(const Node& call, std::string_view name, int s, std::uint16_t reg);
    bool struct_dispatch_dynamic(NodeId receiver, bool is_this, int s) const;
    bool struct_method_dynamic(const Node& node, int s, std::uint16_t dst);
    bool struct_presentation_dynamic(const Node& node, int s, std::uint16_t dst);
    bool emit_struct_fields(const Node& at, const StructInfo& info, std::uint16_t fresh);
    bool compile_struct_factory(const StructFactoryTask& task, std::unique_ptr<Proto>& out);
    int struct_declaration_for(std::string_view name) const;
    int struct_before(std::string_view name, std::uint32_t offset) const;
    bool struct_call_static(std::string_view name, const Node& call) const;
    std::vector<std::shared_ptr<const StructType>> struct_descriptors_;  // B3, per plan_.structs (compiler_structs)
    std::vector<StructFactoryTask> struct_factory_tasks_;
    std::vector<CompileResult::StructSite> struct_registration_sites_;
    int presentation_dispatch(const Node& node, KindSet receiver, std::string_view name, std::uint16_t dst);  // B3
    bool presentation_select(const Node& node, std::string_view name, std::uint16_t dst);  // B4: run-time choice
    bool struct_call(const Node& node, int s, const StructMethodInfo& m, NodeId receiver, int receiver_reg,
                     std::uint16_t dst);
    bool struct_member(const Node& node, int s, bool is_this, std::uint16_t dst);
    bool struct_member_dynamic(const Node& node, std::uint16_t dst);
    bool struct_method(const Node& node, int s, std::uint16_t dst);  // `p.m(args)`, `this.m(args)`
    // A call by name of a struct (refused: only `p := Name(args)`) or, in a
    // method, of a method of its struct: 1 compiled, 0 refused, -1 neither.
    int struct_callee(const Node& node, std::string_view name, std::uint16_t dst);
    bool field_access_ok(const Node& at, int s, std::string_view name, bool is_this, const StructFieldInfo*& field);
    bool field_read(const Node& at, NodeId receiver, const StructFieldInfo& field, std::uint16_t dst);
    bool field_assign(const Node& node, NodeId receiver, const StructFieldInfo& field);
    bool field_update(const Node& node, NodeId receiver, const StructFieldInfo& field);
    // The field a compound/increment target names (`x` in a method, `this.x`,
    // `p.x`), checked (field_access_ok; a refusal sets reason_); nullptr otherwise.
    const StructFieldInfo* struct_target(const Node& target);
    NodeId target_receiver(const Node& target) const { return target.kind == NodeKind::Member ? target.a : kNoNode; }
    struct SafeOverride { NodeId id; std::uint16_t reg; }; std::vector<SafeOverride> safe_overrides_;  // R7 receivers
    struct ChainContext { NodeId root; std::uint16_t result_reg; std::vector<std::size_t> exits; };  // R7 postfix
    std::vector<ChainContext> chains_; std::vector<NodeId> parents_;
    std::uint16_t this_reg_ = 0;  // a method's register holding its instance (D-NEXT-refsem: a reference)
    bool this_in_cell_ = false; std::uint16_t this_cell_reg_ = 0;  // lambdas capture the receiver
    int lambda_struct_override_ = -1; bool fail(const Node& node, std::string reason);
    bool legacy_fatal(const Node& at, std::string message, std::uint16_t dst);  // CP25 (compiler_rules.cpp)
    bool const_write(const Node& node, const Node* value, const std::uint16_t* result, const Binding& b, bool update);
    bool builder_ok();
    std::string_view text(const Node& node) const { return ast_.text(node); }
    bool probe_ = false;
    const GlobalPlan* globals_ = nullptr;
    const std::vector<std::string_view>* module_names_ = nullptr;  // CompileLimits::module_names
    std::unordered_map<std::string_view, Binding> global_bindings_;  // main's binding of each global
    std::unordered_map<std::string_view, Binding> top_level_bindings_;  // every direct top-level declaration
    std::unordered_set<NodeId> top_level_decl_ids_;
    std::unordered_set<NodeId> captured_bindings_;
    std::unordered_set<NodeId> forced_lambda_bodies_;  // R8: same-name schema may be registered later
    std::unordered_set<NodeId> selector_roots_;
    std::unordered_map<NodeId, NodeId> direct_indexed_lambdas_;
    std::unordered_set<std::string_view> declared_names_;
    std::vector<LambdaTask> lambda_tasks_;
    Program* program_ = nullptr;
    mutable std::vector<std::shared_ptr<const TextType>> text_types_;  // text_type_at memo, per NodeId
    std::vector<std::unordered_set<std::string_view>> assigned_fn_;   // collect_assigned per function body
    mutable bool unknown_hit_ = false;
    bool parallel_tasks_ = false, inject_dynamic_calls_ = false;  // R4: compile dynamically-called lambdas
    const Ast& ast_;
    const UnitPlan& plan_;
    const UnitKinds& kinds_;
    std::unique_ptr<FunctionBuilder> fb_;
    NodeId root_ = kNoNode;
    const std::vector<bool>& loop_called_;  // functions called from loop code (rt/prepared.h)
    const std::unordered_set<NodeId>& prepared_lambdas_;
    std::vector<std::vector<bool>> observable_;  // P5: observes the argument text type
    // Per scope (functions, then main): names whose binding type may be
    // double, so that the binding can hold a value of another type.
    std::vector<std::unordered_set<std::string_view>> may_double_;
    // Per scope: names whose binding type is always double (every
    // declaration typed double by its text): any number is assignable.
    std::vector<std::unordered_set<std::string_view>> always_double_;
    // Context of the code being compiled.
    std::size_t function_ = 0;
    int loop_depth_ = 0;
    bool textual_statement_ = false;  // a statement legacy runs textually inside loop code
    int call_args_ = 0;               // inside user-call arguments
    NodeId path_arg_ = kNoNode;       // the user-call argument being compiled (argument_path)
    bool path_allow_nested_ = false;
    NodeId path_chain_ = kNoNode;     // the next receiver of an admitted path argument
    const Node* chain_top_ = nullptr;   // the outermost member/index chain (chain_enter)
    const Node* chain_next_ = nullptr;  // its next receiver
    const Node* print_arg_ = nullptr;   // the native call argument being compiled
    const Node* call_arg_span_ = nullptr;  // an enclosing call argument, through nested calls
    std::string_view global_note_;      // full access path for checked binding reads
    std::uint32_t return_read_offset_ = kNoNode;  // active lambda return expression
    bool global_offset_set_ = false;
    std::uint32_t global_offset_ = 0;
    int index_depth_ = 0;             // inside index brackets
    Scopes scopes_;
    std::unordered_set<std::string_view> assigned_;
    std::vector<Loop> loops_;
    std::vector<int> try_scopes_;  // CP13B: loop depth at each active try entry
    // CP17 unwind release (owner decision, 2026-10-28): a block left normally clears the registers it allocated, so a
    // managed file it abandoned is dropped (and reported) when the block ends, never kept alive by a stale register
    // until a later Error unwinds it silently. Only blocks that can hold a handle (kKindHandle anywhere in them) emit
    // the clears.
    struct BlockRegs {
        std::uint16_t mark = 0, high = 0, outer_high = 0;
        bool clear = false;
    };
    BlockRegs block_begin(NodeId block);
    void block_end(BlockRegs& regs);              // after the block's code: records its range
    void block_clear(const BlockRegs& regs);      // emits the clears (at each normal exit)
    bool block_holds_handles(NodeId block) const;
    std::uint32_t error_call_offset_ = kNoNode, error_call_offset_saved_ = kNoNode;  // `throw error(...)`: the throw
    bool in_function_ = false, in_lambda_ = false; int depth_ = 0;
    static constexpr int kMaxExpressionNesting = 256;  // kMaxUnitTreeDepth
    std::string reason_; DeferredSites deferred_; bool deferred_call(const Node&, std::string_view, std::uint16_t);
    std::uint32_t offset_ = 0; bool positioned_ = false;  // positioned_: offset_ recorded by fail()
};
} // namespace nift::rt::detail
