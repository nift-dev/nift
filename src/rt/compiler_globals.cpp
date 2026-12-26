#include "rt/compiler_globals.h"
#include "rt/module_link.h"

// CP12b globals in the compiler (rt/globals.h): a function's free name that
// resolves to a top-level binding (G1-G3 hold for every use) is that
// binding. Main's frame is at stack base 0, so the binding's value and type
// registers in main are absolute slots; functions read them with GetGlobal
// and write them with SetGlobal. Assignments keep the global's binding-type
// check (D-020); one meaning everywhere (D-018): the same rules as for a
// local, with the binding's analyses (decl kinds, may-double) taken from
// main's declaration.

namespace nift::rt::detail {

const Binding* UnitCompiler::find_binding(std::string_view name) const {
    if (const Binding* local = scopes_.find(name)) return local;
    if (template_variables_) {
        const auto found = template_variables_->find(std::string(name));
        if (found != template_variables_->end()) {
            auto& bindings = const_cast<std::unordered_map<std::string, Binding>&>(template_bindings_);
            auto cached = bindings.find(std::string(name));
            if (cached == bindings.end()) {
                Binding binding;
                binding.global = true;
                binding.template_variable = true;
                binding.reg = found->second;
                cached = bindings.emplace(std::string(name), binding).first;
            }
            return &cached->second;
        }
    }
    const bool method = in_function_ && plan_.is_method(function_);
    if (!method) {
        const auto external = session_bindings_.find(std::string(name));
        if (external != session_bindings_.end()) return &external->second;
        if (in_lambda_) {
            const auto top = top_level_bindings_.find(name);
            return top == top_level_bindings_.end() ? nullptr : &top->second;
        }
    }
    if (!in_function_ || globals_ == nullptr || function_ >= globals_->free.size()) return nullptr;
    const auto& free = globals_->free[function_];
    const auto ref = free.find(name);
    if (ref == free.end() || !ref->second.ok) return nullptr;
    if (method) {
        // An imported method runs with its defining module's own state.
        // Require the binding to be initialized before the struct exists,
        // and leave the implicit field lookup and session behavior intact.
        if (session_ || plan_.coroutines || !plan_.linked || own_field(name)) return nullptr;
        const auto& info = plan_.structs[static_cast<std::size_t>(plan_.method_of[function_])];
        const auto& type = ast_.at(info.decl);
        const auto& declaration = ast_.at(ref->second.decl);
        const auto owner = plan_.linked->locate(type.begin).module;
        if (owner == 0 || declaration.begin >= type.begin ||
            plan_.linked->locate(declaration.begin).module != owner) return nullptr;
    }
    const auto global = global_bindings_.find(name);
    return global == global_bindings_.end() ? nullptr : &global->second;
}

// Main's declaration of a global: remembered for the functions (compiled
// after main) and its binding type kept for them (FunctionBuilder::keep_type).
void UnitCompiler::note_global_declaration(const Node& node, const Binding& binding) {
    if (in_function_) return;
    const std::string_view name = text(ast_.at(node.a));
    if (session_ && top_level_decl_ids_.count(node_id(node))) {
        if (!session_publish(name, binding)) return;
        return;
    }
    if (!top_level_decl_ids_.count(node_id(node))) return;
    Binding global = binding;
    global.global = true;
    top_level_bindings_[name] = global;
    fb_->keep_type(binding.type_reg);
    fb_->emit(OpCode::MarkGlobal, binding.reg);
    if (globals_ == nullptr) return;
    const auto decl = globals_->globals.find(name);
    if (decl == globals_->globals.end() || &ast_.at(decl->second) != &node) return;
    global_bindings_[name] = global;
}

// The binding-type analyses of a global are main's: a function that reads
// it as a free name sees main's may-double / always-double verdicts.
bool UnitCompiler::propagate_global_doubles() {
    if (globals_ == nullptr) return false;
    const std::size_t main = plan_.functions.size();
    bool changed = false;
    for (std::size_t f = 0; f < globals_->free.size() && f < main; ++f)
        for (const auto& entry : globals_->free[f]) {
            if (!entry.second.ok) continue;
            if (may_double_[main].count(entry.first) && may_double_[f].insert(entry.first).second) changed = true;
            if (always_double_[main].count(entry.first)) always_double_[f].insert(entry.first);
        }
    return changed;
}

bool UnitCompiler::global_read(std::uint16_t slot, std::uint16_t& reg) {
    if (!temp(reg)) return false;
    fb_->emit(OpCode::GetGlobal, reg, slot);
    return true;
}

bool UnitCompiler::global_read_value(std::uint16_t slot, std::uint16_t& reg, std::string_view name) {
    if (!temp(reg)) return false;
    const std::uint32_t saved_offset = fb_->offset();
    if (global_offset_set_) fb_->set_offset(global_offset_);
    const std::size_t at = fb_->emit(OpCode::GetGlobalChecked, reg, slot);
    if (global_offset_set_) fb_->set_offset(saved_offset);
    fb_->note(at, std::string(name));
    return true;
}

bool UnitCompiler::global_check_defined(std::uint16_t slot, std::string_view name) {
    const std::size_t at = fb_->emit(OpCode::CheckGlobal, slot);
    fb_->note(at, std::string(name));
    return true;
}

// HAZARD (CP13 phase B requirement), narrowed by B2 (b2-refrep.md): only a
// compound assignment (`g += x`, `g++`; compound_op) takes a global out of its
// slot, so a string append runs in place on the only reference (linear
// `s += t` loops). Between global_take and global_put the slot holds null; a
// catchable fault there is made fatal (vm_exception.cpp, global_taken_), so a
// caught fault never observes the null slot. Arrays and objects are never
// taken (B2: they are references mutated in place in their holder).
bool UnitCompiler::global_take(const Binding& b, std::uint16_t& reg, std::string_view name) {
    std::uint16_t empty = 0;
    if (name.empty() ? !global_read(b.reg, reg) : !global_read_value(b.reg, reg, name)) return false;
    if (!temp(empty)) return false;
    fb_->emit(OpCode::LoadNull, empty);
    const std::uint8_t saved = fb_->flags();
    fb_->set_flags(static_cast<std::uint8_t>(saved | kInstrGlobalTake));
    fb_->emit(OpCode::SetGlobal, b.reg, empty);
    fb_->set_flags(saved);
    return true;
}

void UnitCompiler::global_put(const Binding& b, std::uint16_t reg) {
    if (b.cell) {
        std::uint16_t cell = 0, untyped = 0;
        if (!global_read(b.reg, cell) || !fb_->constant(Value::integer(-1), untyped)) return;
        fb_->emit(OpCode::CellStoreCached, cell, reg);
    } else {
        const std::uint8_t saved = fb_->flags();
        fb_->set_flags(static_cast<std::uint8_t>(saved | kInstrGlobalPut));
        fb_->emit(OpCode::SetGlobal, b.reg, reg);
        fb_->set_flags(saved);
    }
}

bool UnitCompiler::local_register(const Node& node, std::uint16_t& reg) {
    if (safe_override(node_id(node), reg)) return true;
    const Binding* binding = find_binding(text(node));
    if (binding && binding->template_variable) {
        if (!temp(reg)) return false;
        fb_->emit(OpCode::GetGlobal, reg, binding->reg);
        return true;
    }
    if (!binding) {
        if (const StructFieldInfo* field = own_field(text(node))) {  // CP12b: an implicit field
            if (field_in_loop_code()) return fail(node, "context:struct-field");
            return temp(reg) && field_read(node, kNoNode, *field, reg);
        }
        const auto fn = plan_.index.find(text(node));
        if (fn != plan_.index.end()) {
            if (indexed_return(fn->second)) return fail(node, "alias-argument");
            if (!temp(reg)) return false;
            fb_->emit(OpCode::LoadFunction, reg, fn->second);
            return true;
        }
        if (in_lambda_ && !declared_names_.count(text(node))) {
            if (!temp(reg)) return false;
            fb_->note(fb_->emit(OpCode::Undefined, reg), std::string(text(node)));
            return true;
        }
        return fail(node, in_function_ ? "free-name" : "unresolved-name");
    }
    if (binding->global && !binding->cell)
        return global_read_value(binding->reg, reg, global_note_.empty() ? text(node) : global_note_);
    if (!binding->indexed_alias) return read_binding(*binding, reg);
    const auto saved_note = global_note_;
    const auto saved_offset = fb_->offset();
    const bool immediate_member = !binding->forward_indexed_alias && print_arg_ &&
        print_arg_->kind == NodeKind::Member && print_arg_->a == node_id(node) && !saved_note.empty();
    // A direct member read reports the full missing location.
    global_note_ = immediate_member ? saved_note : text(node);
    fb_->set_offset(node.begin);
    const bool loaded = read_binding(*binding, reg);
    fb_->set_offset(saved_offset);
    global_note_ = saved_note;
    return loaded;
}

} // namespace nift::rt::detail
