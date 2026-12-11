#include "rt/compiler_struct_registration.h"
#include "rt/compiler_structs.h"
#include "rt/compiler_presentation.h"
#include "rt/aggregate.h"
#include "rt/string.h"
#include "rt/natives/builtin.h"
#include "rt/native.h"
#include "rt/builtin_bind.h"

// rt-lint: cold-file R8 schema registration, order-aware dispatch and the
// construction recipe retained by the session runtime.

namespace nift::rt::detail {

int UnitCompiler::struct_declaration_for(std::string_view name) const {
    int found = -1;
    for (std::size_t i = 0; i < plan_.structs.size(); ++i)
        if (plan_.structs[i].name == name) found = static_cast<int>(i);
    return found;
}

int UnitCompiler::struct_before(std::string_view name, std::uint32_t offset) const {
    int best = -1;
    std::uint32_t best_begin = 0;
    for (std::size_t i = 0; i < plan_.structs.size(); ++i) {
        const StructInfo& info = plan_.structs[i];
        if (info.name != name || info.decl == kNoNode) continue;
        const std::uint32_t begin = ast_.at(info.decl).begin;
        if (begin >= offset) continue;
        if (best < 0 || begin >= best_begin) { best = static_cast<int>(i); best_begin = begin; }
    }
    return best;
}

bool UnitCompiler::struct_call_static(std::string_view name, const Node& call) const {
    // A function/lambda body may run before its textually earlier declaration.
    // A straight-line call after the declaration is proven in a script and a
    // session alike: the declaration statement executed before the call.
    if (in_function_ || in_lambda_ || current_struct() >= 0) return false;
    return struct_before(name, call.begin) >= 0;
}


bool UnitCompiler::struct_register(const Node& decl) {
    if (decl.a == kNoNode) return fail(decl, "struct-declaration");
    const NodeId declaration = node_id(decl);
    int s = -1;
    for (std::size_t i = 0; i < plan_.structs.size(); ++i)
        if (plan_.structs[i].decl == declaration) { s = static_cast<int>(i); break; }
    if (s < 0) return fail(decl, "struct-declaration");
    const StructInfo& info = plan_.structs[static_cast<std::size_t>(s)];
    std::string display_name(info.name);
    if (session_) {
        const auto schema = session_->schema_templates.find(display_name);
        if (schema != session_->schema_templates.end()) display_name = schema->second->name;
    }
    std::uint16_t type = 0;
    const auto descriptor = struct_descriptor(plan_, session_, struct_descriptors_, s, display_name);
    if (!fb_->struct_type(descriptor, type)) return builder_ok();
    std::uint16_t key = 0;
    if (!fb_->constant(make_string(display_name), key)) return builder_ok();
    if (program_ == nullptr || program_->protos.size() >= 0xffff) return fail(decl, "limit:lambdas");
    const auto slot = static_cast<std::uint16_t>(program_->protos.size());
    program_->protos.push_back(nullptr);
    struct_factory_tasks_.push_back(StructFactoryTask{s, slot});
    std::vector<StructMethodRegistration> methods;
    methods.reserve(info.methods.size());
    for (const StructMethodInfo& method : info.methods)
        methods.push_back(StructMethodRegistration{
            std::string(method.name), static_cast<std::uint16_t>(method.function + 1), method.priv});
    program_->struct_registrations.push_back(StructRegistration{display_name, descriptor, slot, std::move(methods)});
    struct_registration_sites_.push_back(CompileResult::StructSite{
        display_name, decl.begin, descriptor->version, descriptor});
    fb_->set_offset(site(decl));
    fb_->emit(OpCode::StructRegister, key, slot, type);
    return builder_ok();
}


// R8: order/version-aware construction. A registered schema wins; otherwise
// the ordinary lexical binding/callable (or undefined-callable after its
// arguments) is used. The schema arity check runs before any argument.
bool UnitCompiler::struct_dynamic(const Node& call, std::string_view name, int s, std::uint16_t reg) {
    (void)s;
    if (!plain_postfix(call) || !no_trailing_comma(call)) return false;
    std::uint16_t key = 0;
    if (!fb_->constant(make_string(name), key)) return builder_ok();
    const bool in_return = (fb_->flags() & kInstrReturnCall) != 0;
    const auto error_offset = [&] {
        return in_return && deferred_.return_statement != 0 ? deferred_.return_statement : site(call);
    };
    const std::uint16_t mark = fb_->top();
    std::uint16_t registered = 0;
    if (!temp(registered)) return false;
    fb_->set_offset(site(call));
    fb_->emit(OpCode::StructRegistered, registered, key);
    const std::size_t fallback = fb_->emit(OpCode::JmpFalse, registered);

    fb_->set_offset(error_offset());
    std::string arity_message = "struct constructor argument count mismatch: " + std::string(name);
    if (in_return) arity_message = "return: " + arity_message;
    const std::size_t arity = fb_->note(
        fb_->emit(OpCode::StructArity, key,
                  static_cast<std::uint16_t>(call.count)), std::move(arity_message));
    fb_->mark_deferred_raise(arity);
    std::uint16_t callee = 0;
    if (!temp(callee)) return false;
    const std::uint16_t base = fb_->top();
    if (!operand_window(base, call.count)) return false;
    const NodeId* args = ast_.list(call);
    for (std::uint32_t k = 0; k < call.count; ++k)
        if (!window_value(args[k], static_cast<std::uint16_t>(base + k))) return false;
    fb_->emit(OpCode::StructFactory, callee, key);
    const std::size_t called = fb_->emit(OpCode::CallValue, base, callee,
                                         static_cast<std::uint16_t>(call.count));
    fb_->note(called, std::string(name), false, false, session_ && (fb_->flags() & kInstrReturnCall));
    if (reg != base) fb_->emit(OpCode::Move, reg, base);
    const std::size_t done = fb_->emit(OpCode::Jmp);

    if (!fb_->patch(fallback, fb_->here())) return builder_ok();
    const Binding* bound = find_binding(name);
    if (bound != nullptr) {
        std::uint16_t fallback_callee = 0;
        if (!temp(fallback_callee) || !expr_to(call.a, fallback_callee)) return false;
        const std::uint16_t fallback_base = fb_->top();
        if (!operand_window(fallback_base, call.count)) return false;
        for (std::uint32_t k = 0; k < call.count; ++k)
            if (!window_value(args[k], static_cast<std::uint16_t>(fallback_base + k))) return false;
        const OpCode op = (plan_.coroutines || session_) ? OpCode::CallValueAny : OpCode::CallValue;
        const std::size_t at = fb_->emit(op, fallback_base, fallback_callee,
                                         static_cast<std::uint16_t>(call.count));
        fb_->note(at, std::string(name), false, false, session_ && (fb_->flags() & kInstrReturnCall));
        if (reg != fallback_base) fb_->emit(OpCode::Move, reg, fallback_base);
    } else {
        const std::uint16_t fail_base = fb_->top();
        if (!operand_window(fail_base, call.count)) return false;
        for (std::uint32_t k = 0; k < call.count; ++k)
            if (!window_value(args[k], static_cast<std::uint16_t>(fail_base + k))) return false;
        fb_->set_offset(error_offset());
        std::string message = "undefined callable: " + std::string(name);
        if (in_return) message = "return: " + message;
        const std::size_t at = fb_->note(fb_->emit(OpCode::Undefined, reg, 1), std::move(message));
        fb_->mark_deferred_raise(at);
        fb_->emit(OpCode::LoadNull, reg);
    }
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    fb_->release_to(mark);
    return builder_ok();
}


// The construction recipe of one schema version: fields then its constructor.
// The factory is registered where the declaration executes and keeps this
// Program alive while the recipe is the current one.
bool UnitCompiler::compile_struct_factory(const StructFactoryTask& task, std::unique_ptr<Proto>& out) {
    auto saved_fb = std::move(fb_);
    const Scopes saved_scopes = scopes_;
    const std::vector<Loop> saved_loops = loops_;
    const std::vector<int> saved_try_scopes = try_scopes_;
    const std::unordered_set<std::string_view> saved_assigned = assigned_;
    const bool saved_in_function = in_function_;
    const bool saved_in_lambda = in_lambda_;
    const std::size_t saved_function = function_;
    const int saved_loop_depth = loop_depth_;
    const bool saved_textual = textual_statement_;
    const int saved_call_args = call_args_;
    const int saved_index_depth = index_depth_;
    const NodeId saved_path_arg = path_arg_;
    const NodeId saved_path_chain = path_chain_;
    const Node* saved_chain_top = chain_top_;
    const Node* saved_chain_next = chain_next_;
    const Node* saved_print_arg = print_arg_;
    const Node* saved_print_span = call_arg_span_;
    const int saved_depth = depth_;
    const bool saved_probe = probe_;
    const std::string saved_reason = reason_;
    const std::uint32_t saved_offset = offset_; const bool saved_positioned = positioned_;
    struct Restore {
        UnitCompiler& c;
        decltype(c.fb_) fb; Scopes scopes; std::vector<Loop> loops; std::vector<int> try_scopes;
        std::unordered_set<std::string_view> assigned; bool in_function, in_lambda; std::size_t function;
        int loop_depth; bool textual; int call_args, index_depth; NodeId path_arg, path_chain;
        const Node* chain_top; const Node* chain_next; const Node* print_arg; const Node* print_span;
        int depth; bool probe; std::string reason; std::uint32_t offset; bool positioned;
        ~Restore() {
            c.fb_ = std::move(fb); c.scopes_ = std::move(scopes); c.loops_ = std::move(loops);
            c.try_scopes_ = std::move(try_scopes); c.assigned_ = std::move(assigned);
            c.in_function_ = in_function; c.in_lambda_ = in_lambda; c.function_ = function;
            c.loop_depth_ = loop_depth; c.textual_statement_ = textual; c.call_args_ = call_args;
            c.index_depth_ = index_depth; c.path_arg_ = path_arg; c.path_chain_ = path_chain;
            c.chain_top_ = chain_top; c.chain_next_ = chain_next; c.print_arg_ = print_arg;
            c.call_arg_span_ = print_span; c.depth_ = depth; c.probe_ = probe; c.reason_ = reason;
            c.offset_ = offset; c.positioned_ = positioned;
        }
    } restore{*this, std::move(saved_fb), saved_scopes, saved_loops, saved_try_scopes, saved_assigned,
              saved_in_function, saved_in_lambda, saved_function, saved_loop_depth, saved_textual,
              saved_call_args, saved_index_depth, saved_path_arg, saved_path_chain, saved_chain_top,
              saved_chain_next, saved_print_arg, saved_print_span, saved_depth, saved_probe, saved_reason,
              saved_offset, saved_positioned};
    const StructInfo& info = plan_.structs[static_cast<std::size_t>(task.s)];
    in_function_ = true;
    in_lambda_ = false;
    function_ = plan_.functions.size();
    loop_depth_ = 0;
    textual_statement_ = false;
    call_args_ = 0;
    index_depth_ = 0;
    path_arg_ = path_chain_ = kNoNode;
    chain_top_ = chain_next_ = nullptr;
    print_arg_ = nullptr;
    call_arg_span_ = nullptr;
    depth_ = 0;
    probe_ = false;
    reason_.clear();
    offset_ = 0; positioned_ = false;
    begin("struct " + std::string(info.name), kNoNode);
    const std::uint16_t arity = info.ctor < 0 ? 0
        : info.methods[static_cast<std::size_t>(info.ctor)].params;
    for (std::uint16_t k = 0; k < arity; ++k) { std::uint16_t reg = 0; if (!fb_->alloc(reg)) return false; }
    fb_->set_params(arity);
    std::string display_name(info.name);
    if (session_) {
        const auto schema = session_->schema_templates.find(display_name);
        if (schema != session_->schema_templates.end()) display_name = schema->second->name;
    }
    std::uint16_t type = 0;
    const auto descriptor = struct_descriptor(plan_, session_, struct_descriptors_, task.s, display_name);
    if (!fb_->struct_type(descriptor, type)) return false;
    std::uint16_t instance = 0;
    if (!fb_->alloc(instance)) return false;
    fb_->set_offset(site(ast_.at(info.decl)));
    fb_->emit(OpCode::NewStruct, instance, type);
    if (!emit_struct_fields(ast_.at(info.decl), info, instance)) return false;
    if (info.ctor >= 0) {
        std::uint16_t base = 0;
        if (!fb_->alloc(base)) return false;
        for (std::uint16_t k = 0; k < arity; ++k) { std::uint16_t arg = 0; if (!fb_->alloc(arg)) return false; }
        std::uint16_t untyped = 0;
        if (!fb_->constant(Value::integer(-1), untyped)) return false;
        for (std::uint16_t k = 0; k < arity; ++k) { std::uint16_t treg = 0; if (!fb_->alloc(treg)) return false; }
        fb_->emit(OpCode::Move, base, instance);
        for (std::uint16_t k = 0; k < arity; ++k)
            fb_->emit(OpCode::Move, static_cast<std::uint16_t>(base + 1 + k), k);
        for (std::uint16_t k = 0; k < arity; ++k)
            fb_->emit(OpCode::LoadK, static_cast<std::uint16_t>(base + 1 + arity + k),
                      static_cast<std::uint16_t>(untyped & ~kConstantBit));
        const std::size_t at = fb_->emit(OpCode::Call, base,
            static_cast<std::uint16_t>(info.methods[static_cast<std::size_t>(info.ctor)].function + 1),
            static_cast<std::uint16_t>(arity + 1));
        fb_->note(at, std::string(info.name));
    }
    fb_->emit(OpCode::Return, instance);
    fb_->drop_unread_types();
    return finish(out);
}


bool UnitCompiler::struct_initializer(const Node& init, std::string_view init_name, int schema,
                                      std::uint16_t reg, Binding& binding) {
    const bool known_schema = schema >= 0 ||
        (!init_name.empty() && session_ && session_->struct_names.count(std::string(init_name)) != 0);
    if (!known_schema) return expr_to(node_id(init), reg);
    if (schema >= 0 && struct_call_static(init_name, init)) {
        binding.struct_id = struct_before(init_name, init.begin);
        binding.struct_static = true;
        return struct_construct(init, binding.struct_id, reg);
    }
    // A dynamic call may use an earlier registered schema. Without a same-name
    // lexical value the receiver is still a struct for field/method analysis;
    // the runtime instance keeps its own descriptor.
    if (schema >= 0 && find_binding(init_name) == nullptr) {
        const int before = struct_before(init_name, init.begin);
        binding.struct_id = before >= 0 ? before : schema;
    }
    return struct_dynamic(init, init_name, schema, reg);
}


// R8 method dispatch: a receiver whose descriptor version this unit cannot
// prove goes through the instance's own version. `this` and a binding built by
// a provably earlier declaration keep the static fast path.
bool UnitCompiler::struct_dispatch_dynamic(NodeId receiver, bool is_this, int s) const {
    if (is_this || s < 0) return false;
    const std::string_view name = plan_.structs[static_cast<std::size_t>(s)].name;
    std::size_t declarations = 0;
    for (const StructInfo& info : plan_.structs)
        if (info.name == name) ++declarations;
    const bool session_versions = session_ && session_->struct_names.count(std::string(name)) != 0;
    if (declarations <= 1 && !session_versions) return false;
    if (receiver != kNoNode) {
        const Node& object = ast_.at(receiver);
        if (object.kind == NodeKind::Ident) {
            const Binding* binding = find_binding(text(object));
            if (binding != nullptr && binding->struct_static && binding->struct_id == s) return false;
        }
    }
    return true;
}

// An ordinary method call on an ambiguous receiver: look up the method in the
// runtime recipe of the instance's descriptor version, check its arity before
// any argument runs, then call it with the hidden receiver.
// A field read on an instance whose schema version is not statically known:
// the runtime field lookup is already keyed by atom, so it stays correct for
// every descriptor version. Legacy refuses field access in loop code (L42).
bool UnitCompiler::struct_member_dynamic(const Node& node, std::uint16_t dst) {
    if (field_in_loop_code()) return fail(node, "context:struct-field");
    const std::uint16_t mark = fb_->top();
    std::uint16_t slot = 0;
    if (!temp(slot) || !expr_to(node.a, slot)) return false;
    const Atom key = atom(text(ast_.at(node.b)));
    if (key.id > 0xffff) return fail(node, "limit:atoms");
    fb_->set_offset(site(node));
    fb_->note(fb_->emit(OpCode::FieldGet, dst, slot, static_cast<std::uint16_t>(key.id)),
              std::string(text(ast_.at(node.b))));
    fb_->release_to(mark > dst ? mark : static_cast<std::uint16_t>(dst + 1));
    return builder_ok();
}

bool UnitCompiler::struct_method_dynamic(const Node& node, int s, std::uint16_t dst) {
    (void)s;
    const Node& callee = ast_.at(node.a);
    const std::string_view name = text(ast_.at(callee.b));
    if (!plain_postfix(node) || !plain_postfix(callee) || !no_trailing_comma(node)) return false;
    const std::uint16_t mark = fb_->top();
    std::uint16_t receiver_slot = 0;
    if (!temp(receiver_slot) || !expr_to(callee.a, receiver_slot)) return false;
    std::uint16_t name_key = 0;
    if (!fb_->constant(make_string(name), name_key)) return builder_ok();
    std::uint16_t callee_reg = 0;
    if (!temp(callee_reg)) return false;
    fb_->set_offset(site(node));
    const std::size_t lookup = fb_->emit(OpCode::StructMethod, callee_reg, receiver_slot, name_key);
    fb_->note(lookup, std::string(name));
    const std::size_t found = fb_->emit(OpCode::JmpNotNull, callee_reg);

    // Null (no method in the instance's schema version): the ordinary missing
    // method error, before any argument runs. JmpNotNull skips this block.
    fb_->set_offset(site(node));
    const std::size_t absent = fb_->note(
        fb_->emit(OpCode::Undefined, dst, 1), "struct has no method: " + std::string(name));
    fb_->mark_deferred_raise(absent);
    fb_->emit(OpCode::LoadNull, dst);
    const std::size_t done = fb_->emit(OpCode::Jmp);

    if (!fb_->patch(found, fb_->here())) return builder_ok();
    std::uint16_t argc_key = 0;
    if (!fb_->constant(Value::integer(node.count), argc_key)) return builder_ok();
    fb_->set_offset(site(node));
    fb_->emit(OpCode::StructMethodArity, callee_reg, argc_key);
    const std::uint16_t base = fb_->top();
    if (!operand_window(base, node.count + 1)) return false;
    fb_->emit(OpCode::Move, base, receiver_slot);
    const NodeId* args = ast_.list(node);
    for (std::uint32_t k = 0; k < node.count; ++k)
        if (!window_value(args[k], static_cast<std::uint16_t>(base + 1 + k))) return false;
    const bool numeric_return = session_ && (fb_->flags() & kInstrReturnCall);
    const std::size_t at = fb_->emit(OpCode::CallValue, base, callee_reg,
                                     static_cast<std::uint16_t>(node.count + 1));
    fb_->note(at, std::string(name), false, false, numeric_return);
    if (dst != base) fb_->emit(OpCode::Move, dst, base);
    if (!fb_->patch(done, fb_->here())) return builder_ok();
    fb_->release_to(mark);
    return builder_ok();
}

} // namespace nift::rt::detail
