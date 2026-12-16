#include "rt/vm_struct.h"
#include "rt/shared_state.h"

#include "rt/aggregate.h"
#include "rt/vm_in_place.h"
#include "rt/atom.h"
#include "rt/cell.h"
#include "rt/mutation.h"
#include "rt/vm_ops.h"
#include "rt/string.h"
#include "rt/parallel_task.h"
#include <unordered_set>

// rt-lint: cold-file struct instance operations (CP12b): construction, field
// reads and writes through a register holding the instance, and the field
// binding-type check. Instances are identity-bearing references
// (D-NEXT-refsem #1): every register or binding holding one shares the
// object, and FieldSet changes it in place, visible through every alias.

namespace nift::rt {

namespace {
std::string note_of(const Note* note) { return note == nullptr ? std::string() : note->text; }

const Value& rk(const Value* R, const Value* K, std::uint16_t x) {
    return (x & kConstantBit) ? K[x & 0x7fffu] : R[x];
}
std::string schema_name(const Value* R, const Value* K, std::uint16_t operand) {
    const Value& value = rk(R, K, operand);
    return value.is(Kind::String) ? std::string(string_view_of(value)) : std::string();
}
} // namespace

void Vm::register_struct_recipe(std::string_view name, const std::shared_ptr<const StructType>& type,
                                const Proto* factory, std::shared_ptr<const Program> owner,
                                const std::vector<StructMethodRegistration>* methods) {
    const std::uint16_t arity = factory == nullptr ? 0 : factory->nparams;
    StructRecipe recipe{type, std::move(owner), factory, arity, {}};
    if (methods != nullptr) {
        recipe.methods.reserve(methods->size());
        for (const auto& method : *methods) {
            if (method.proto >= protos_.size()) continue;
            recipe.methods.push_back(StructMethodRecipe{method.name, protos_[method.proto], method.priv});
        }
    }
    if (type) struct_versions_[type->version] = recipe;
    struct_recipes_[std::string(name)] = std::move(recipe);
}

void Vm::seed_registered_structs() {
    if (options_.registered_struct_versions.empty()) return;
    for (const auto& registration : program_.struct_registrations) {
        if (std::find(options_.registered_struct_versions.begin(), options_.registered_struct_versions.end(),
                      registration.type->version) == options_.registered_struct_versions.end()) continue;
        if (registration.factory_proto >= protos_.size()) continue;
        register_struct_recipe(registration.name, registration.type, protos_[registration.factory_proto],
                               options_.program_keepalive, &registration.methods);
    }
}

void Vm::prune_struct_recipes() {
    // An in-flight parallel task was seeded with the versions current at spawn
    // and can construct one after this isolate redefines it. Keep every recipe
    // until the task family is idle; the next prune reclaims it.
    if (options_.parallel && options_.parallel->active() > 0) return;
    std::unordered_set<std::uint64_t> current;
    current.reserve(struct_recipes_.size());
    for (const auto& entry : struct_recipes_)
        if (entry.second.type) current.insert(entry.second.type->version);
    for (auto it = struct_versions_.begin(); it != struct_versions_.end();) {
        const auto& recipe = it->second;
        const bool pinned = options_.parallel && options_.parallel->version_pinned(it->first);
        if (!recipe.type || (current.count(it->first) == 0 && !pinned &&
                             recipe.type->live_instance_count() == 0))
            it = struct_versions_.erase(it);
        else ++it;
    }
}

std::optional<std::uint64_t> Vm::registered_struct_version(std::string_view name) const {
    const auto found = struct_recipes_.find(std::string(name));
    if (found == struct_recipes_.end() || !found->second.type) return std::nullopt;
    return found->second.type->version;
}

std::vector<std::uint64_t> Vm::registered_struct_versions() const {
    std::vector<std::uint64_t> versions;
    versions.reserve(struct_versions_.size());
    for (const auto& entry : struct_versions_) if (entry.second.type) versions.push_back(entry.first);
    return versions;
}

bool Vm::struct_method_op(const Instr& in, const Note* note, Value* R, const Value* K, Fault& fault,
                           [[maybe_unused]] const Proto* proto) {
    R[in.a] = Value::null();
    const Value& receiver = rk(R, K, in.b);
    if (!receiver.is(Kind::Struct)) return true;
    const auto found = struct_versions_.find(struct_type_ref(receiver)->version);
    if (found == struct_versions_.end()) return true;
    const std::string name = schema_name(R, K, in.c);
    const StructMethodRecipe* method = nullptr;
    for (const auto& candidate : found->second.methods)
        if (candidate.name == name) { method = &candidate; break; }
    if (method == nullptr || method->proto == nullptr) return true;
    if (in.op == OpCode::StructMethodPresentation) {
        if (method->priv || !method->proto->accepts_arity(1)) return true;
    } else if (method->priv &&
               (in.op == OpCode::StructMethodPublic ||
                (in.op == OpCode::StructMethodOwn &&
                 (note == nullptr || note->text != struct_type(receiver).name)))) {
        return raise(fault, StopReason::Error,
                     std::string(note != nullptr && note->return_prefix ? "return: " : "") +
                     "private struct method: " + name);
    }
    auto* function = new FunctionObject();
    function->name = name;
    function->code = method->proto;
    function->program_owner = found->second.owner;
    heap_retally(function);
    R[in.a] = Value::adopt(function);
    return true;
}

bool Vm::struct_op(const Instr& in, const Note* note, Value* R, const Value* K, Fault& fault, const Proto* proto) {
    switch (in.op) {
        case OpCode::StructRegister: {
            if (in.b >= protos_.size() || in.c >= proto->struct_types.size())
                return internal(fault, "struct registration operand");
            const Proto* factory = protos_[in.b];
            if (factory == nullptr) return internal(fault, "struct factory operand");
            auto owner = factory->session_owner.lock();
            if (!owner) owner = options_.program_keepalive;
            const auto& descriptor = proto->struct_types[in.c];
            const std::vector<StructMethodRegistration>* methods = nullptr;
            const auto unit = proto->session_owner.lock();
            const Program& metadata = unit ? *unit : program_;
            for (const auto& registration : metadata.struct_registrations)
                if (registration.type && registration.type->version == descriptor->version) {
                    methods = &registration.methods; break;
                }
            register_struct_recipe(schema_name(R, K, in.a), descriptor, factory, std::move(owner), methods);
            prune_struct_recipes();
            return true;
        }
        case OpCode::StructRegistered:
            R[in.a] = Value::boolean(struct_recipes_.find(schema_name(R, K, in.b)) != struct_recipes_.end());
            return true;
        case OpCode::StructArity: {
            const auto found = struct_recipes_.find(schema_name(R, K, in.a));
            if (found == struct_recipes_.end()) return true;
            const auto* code = found->second.factory;
            if (code != nullptr && code->accepts_arity(in.b)) return true;
            return raise(fault, StopReason::Error,
                         note ? note->text : "struct constructor argument count mismatch: " +
                             std::string(found->second.type ? found->second.type->name : std::string()));
        }
        case OpCode::StructFactory: {
            const auto found = struct_recipes_.find(schema_name(R, K, in.b));
            if (found == struct_recipes_.end() || found->second.factory == nullptr) {
                R[in.a] = Value::null();
                return true;
            }
            auto* function = new FunctionObject();
            function->name = found->first;
            function->code = found->second.factory;
            function->program_owner = found->second.owner;
            heap_retally(function);
            R[in.a] = Value::adopt(function);
            return true;
        }
        case OpCode::StructMethod: case OpCode::StructMethodPublic: case OpCode::StructMethodOwn:
        case OpCode::StructMethodPresentation:
            return struct_method_op(in, note, R, K, fault, proto);
        case OpCode::StructMethodArity: {
            const Value& callee = rk(R, K, in.a);
            if (!callee.is(Kind::Function)) return true;
            const auto* function = callee.heap_as<FunctionObject>();
            const auto* code = static_cast<const Proto*>(function->code);
            const std::int64_t argc = rk(R, K, in.b).as_int();
            if (argc < 0 || argc > 0xffff) return true;
            if (code != nullptr && code->accepts_arity(static_cast<std::uint16_t>(argc + 1))) return true;
            return raise(fault, StopReason::Error,
                         note != nullptr && !note->text.empty() ? note->text
                                                               : "struct method argument count mismatch");
        }
        case OpCode::NewStruct: R[in.a] = make_struct(proto->struct_types[in.b]); return true;  // B3: its descriptor
        case OpCode::StructIs: {  // B4: an instance of that declaration (descriptor versions are unique per compile)
            const Value& v = R[in.b];
            const bool is = v.is(Kind::Struct) &&
#if !(defined(NIFT_B4_MUTANT) && NIFT_B4_MUTANT == 7)
                            v.heap_as<StructObject>()->type->version == proto->struct_types[in.c]->version;
#else
                            true;  // A7: any instance counts (the runtime descriptor is ignored)
#endif
            R[in.a] = Value::boolean(is);
            return true;
        }
        // Tooling 2 (in place, tooling.md 2.4): the instance NewStruct made in this
        // register, filled field by field across instructions.
        case OpCode::StructAdd: {
            const build::InPlaceKey key = VmInPlace::key();
            const Value& value = rk(R, K, in.c);
            if (unsafe_aggregate_handle(value))
                return raise(fault, StopReason::Error, "host-handle-flow: cannot store a handle in an aggregate");
            // rt-lint: storage-ok fresh, the instance NewStruct just made
            Construction::struct_add_field(key, R[in.a], Atom{in.b}, value);
            return true;
        }
        case OpCode::FieldGet: {
            const Value& instance = R[in.b];
            const Value* field = instance.is(Kind::Struct) ? struct_get(instance, Atom{in.c}) : nullptr;
            if (field == nullptr) return raise(fault, StopReason::Error, "struct has no field: " + note_of(note));
            R[in.a] = *field;
            return true;
        }
        case OpCode::FieldGetPublic: {
            const Value& instance = R[in.b];
            const std::string prefix = note != nullptr && note->return_prefix ? "return: " : "";
            const Value* field = instance.is(Kind::Struct) ? struct_get(instance, Atom{in.c}) : nullptr;
            if (field == nullptr)
                return raise(fault, StopReason::Error, prefix + "struct has no field: " + note_of(note));
            if (instance.is(Kind::Struct)) {
                const auto position = struct_type(instance).position(note_of(note));
                if (position >= 0 && struct_type(instance).is_private(static_cast<std::size_t>(position)))
                    return raise(fault, StopReason::Error, prefix + "private struct field: " + note_of(note));
            }
            R[in.a] = *field;
            return true;
        }
        case OpCode::FieldSet: {
            Value& instance = R[in.a];
            if (!instance.is(Kind::Struct) || !struct_get(instance, Atom{in.b}))
                return raise(fault, StopReason::Error, "struct has no field: " + note_of(note));
            const Value& stored = rk(R, K, in.c);
            if (__builtin_expect(options_.caller_owned_containers != nullptr, 0) &&
                reject_unsafe_callable_store(R[in.a], stored, options_.unsafe_callable_codes,
                                             options_.caller_owned_containers, fault)) return false;
            // B1: through the mutation protocol (immutability, then the
            // D-NEXT-refsem #4 cycle check before the field changes).
            const mutation::Outcome out = mutation::field_set(instance, Atom{in.b}, stored, mutation_env(note));
            if (out.ok()) return true;
            return mutation_failed(fault, proto, in, out, instance.heap(), stored,
                                   "assignment would create a cyclic reference: " + note_of(note));
        }
        case OpCode::CheckField: {
            // Legacy's three wordings: through a member (`this.x = v`, `p.x = v`),
            // an implicit field in a method (`x = v`), its compound (`x += v`).
            const std::int64_t from = fast_tag(rk(R, K, in.a)), to = rk(R, K, in.b).as_int();
            if (tag_assignable(from, to)) return true;
            if (in.c == 0) return raise(fault, StopReason::Error, "cannot change struct field type: " + note_of(note));
            const char* what = in.c == 1 ? " struct field '" : " binding '";
            return raise(fault, StopReason::Error, std::string("cannot assign ") + binding_type_name(from) + " to " +
                                                       binding_type_name(to) + what + note_of(note) + "'");
        }
        default: return raise(fault, StopReason::Internal, "unexpected opcode");
    }
}

} // namespace nift::rt
