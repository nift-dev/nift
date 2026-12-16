#include "rt/isolate_snapshot.h"
#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/heap.h"
#include <limits>
#include <unordered_map>
#include <unordered_set>
namespace nift::rt {
namespace {
const std::uint16_t* atom_operand(const Instr& in) {
    switch (in.op) {
        case OpCode::ObjectSet:
        case OpCode::StructAdd: case OpCode::FieldSet: return &in.b;
        case OpCode::GetMember: case OpCode::FieldGet: case OpCode::FieldGetPublic: return &in.c;

        default: return nullptr;
    }
}
}
namespace {
bool contains_shared_state(const Value& root) {
    std::vector<const Value*> pending{&root};
    std::unordered_set<const void*> seen;
    while (!pending.empty()) {
        const Value& value = *pending.back(); pending.pop_back();
        if (value.is(Kind::Handle) || value.is(Kind::Future)) return true;
        if (!value.is_heap() || !seen.insert(value.heap()).second) continue;
        switch (value.kind()) {
            case Kind::Array:
                for (const Value& item : array_items(value)) pending.push_back(&item);
                break;
            case Kind::Object:
                for (const auto& entry : value.heap_as<ObjectObject>()->entries) pending.push_back(&entry.second);
                break;
            case Kind::Function:
                for (const Value& item : value.heap_as<FunctionObject>()->upvalues) pending.push_back(&item);
                break;
            case Kind::Error:
                pending.push_back(&value.heap_as<ErrorObject>()->cause);
                break;
            case Kind::Cell:
                pending.push_back(&value.heap_as<CellObject>()->value);
                break;
            case Kind::Struct:
                for (const auto& field : value.heap_as<StructObject>()->fields) pending.push_back(&field.second);
                break;
            case Kind::Collection:
                for (const Value& item : value.heap_as<CollectionObject>()->items) pending.push_back(&item);
                break;
            default: break;
        }
    }
    return false;
}
bool build_snapshot(const Program& source, const TransferProtoMap& map,
                    std::shared_ptr<ParallelProgramSnapshot>& snapshot,
                    std::string& error, std::size_t first) {
    std::unordered_set<std::uint16_t> used_atoms;
    if (first > source.protos.size()) { error = "invalid snapshot range"; return false; }
    const std::size_t count = source.protos.size() - first;
    auto next = std::make_shared<ParallelProgramSnapshot>();
    auto copy = std::make_shared<Program>();
    copy->has_collection_boundaries = source.has_collection_boundaries;
    copy->has_coroutines = source.has_coroutines;
    for (const auto& registration : source.struct_registrations) {
        if (registration.factory_proto < first) continue;
        auto adjusted = registration;
        adjusted.factory_proto = static_cast<std::uint16_t>(registration.factory_proto - first);
        for (auto& method : adjusted.methods)
            if (method.proto >= first) method.proto = static_cast<std::uint16_t>(method.proto - first);
        copy->struct_registrations.push_back(std::move(adjusted));
    }
    std::unordered_map<const Proto*, std::size_t> indices;
    for (std::size_t i = 0; i < count; ++i) {
        indices.emplace(source.protos[first + i].get(), i);
        copy->protos.push_back(std::make_unique<Proto>());
    }
    // The flattened constants array is local and unpublished: nothing outside
    // this function can reach it, and it lives only until encode() below reads
    // it. Fill it in one pass at exactly reserved capacity. Per-element
    // array_push would relocate the whole array on every push in checked builds
    // (NIFT_RT_RELOCATE_ON_MUTATION), which is quadratic in the constant count.
    // `items` is the only reference into it and no other operation on
    // `constants` happens before encode(); the reserved capacity means no
    // push_back reallocates, so the heap tally make_array recorded stays exact.
    std::size_t constant_total = 0;
    for (std::size_t i = 0; i < count; ++i) constant_total += source.protos[first + i]->constants.size();
    build::ArrayBulk constant_builder(constant_total);
    bool holds_identity = false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& src = *source.protos[first + i]; auto& dst = *copy->protos[i];
        dst.name = src.name; dst.is_async = src.is_async;
        dst.variadic = src.variadic;
        dst.nparams = src.nparams; dst.nregs = src.nregs;
        dst.collection_expression_view = src.collection_expression_view;
        dst.code = src.code; dst.offsets = src.offsets;
        for (auto& in : dst.code)  // a nested isolate's own wrapper offset, undone (fix (c))
            if (first != 0 && proto_operand(in.op)) {
                if (in.b < first) { error = "proto operand is out of range"; return false; }
#if !(defined(NIFT_ASYNC_MEMORY_MUTANT) && NIFT_ASYNC_MEMORY_MUTANT == 4)  // test-only: the offset off by one
                in.b = static_cast<std::uint16_t>(in.b - first);
#endif
            }
        for (const auto& in : src.code) if (auto operand = atom_operand(in)) used_atoms.insert(*operand);
        dst.notes = src.notes; dst.note_table = src.note_table;
        // B3: struct descriptors by value (never the source isolate's objects);
        // the task interns them in its own table (isolate_task.cpp clone_proto).
        for (const auto& type : src.struct_types) dst.struct_types.push_back(std::make_shared<StructType>(*type));
        if (src.collection_entry) dst.collection_entry = copy->protos.at(indices.at(src.collection_entry)).get();
        next->constant_counts.push_back(src.constants.size());
        for (const auto& v : src.constants) {
            holds_identity = holds_identity || v.is(Kind::Array) || v.is(Kind::Object) || may_contain_identity(v);
            constant_builder.append(v);
        }
        std::uint32_t wire = std::numeric_limits<std::uint32_t>::max();
        (void)map.index_of(&src, wire); next->proto_wires.push_back(wire);
    }
    // the bulk builder marks raw storage conservatively; keep the exact summary
    // that per-element stores would have left (aggregate.h; B2: a nested
    // array or object marks it too).
    if (!holds_identity) constant_builder.holds_no_reference();
    const Value constants = std::move(constant_builder).publish();
    if (contains_shared_state(constants)) { error = "program snapshot contains shared state"; return false; }
    if (next->constants_graph.encode(constants, map, error) != TransferStatus::Ok) return false;
    if (!next->constants_graph.shared_backings().empty() || !next->constants_graph.task_backings().empty()) {
        error = "program snapshot contains shared state"; return false;
    }
    auto& table = AtomTable::current();
    for (auto id : used_atoms) {
        if (id >= table.size()) { error = "invalid source atom operand"; return false; }
        next->atom_names.emplace_back(id, table.text(Atom{id}));
    }
    next->program = std::move(copy);
    snapshot = std::move(next);
    return true;
}
} // namespace

bool snapshot_isolate_program(const Program& source, const TransferProtoMap& map,
                              IsolateTaskInput& input, std::shared_ptr<const Program>& metadata,
                              std::string& error, std::size_t first) {
    std::shared_ptr<ParallelProgramSnapshot> snapshot;
    if (!build_snapshot(source, map, snapshot, error, first)) return false;
    input.snapshot = snapshot;
    metadata = snapshot->program;
    input.has_program_snapshot = true;
    return true;
}

bool snapshot_isolate_program_cached(const Program& source, const TransferProtoMap& map,
                                     IsolateTaskInput& input, std::shared_ptr<const Program>& metadata,
                                     std::string& error, std::size_t first,
                                     std::shared_ptr<ParallelProgramSnapshot>& cache) {
    if (cache && cache->source == &source && cache->map == &map && cache->map_domain == map.domain() &&
        cache->first == first) {
        input.snapshot = cache;
        metadata = cache->program;
        input.has_program_snapshot = true;
        return true;
    }
    std::shared_ptr<ParallelProgramSnapshot> next;
    if (!build_snapshot(source, map, next, error, first)) return false;
    next->source = &source;
    next->map = &map;
    next->map_domain = map.domain();
    next->first = first;
    input.snapshot = next;
    metadata = next->program;
    input.has_program_snapshot = true;
    cache = std::move(next);
    return true;
}

bool remap_isolate_atoms(Program& clone, const IsolateTaskInput& input, std::string& error) {
    if (input.has_program_snapshot) {
        if (!input.snapshot) { error = "missing program snapshot"; return false; }
        std::unordered_map<std::uint16_t, std::uint16_t> atoms;
        for (const auto& name : input.snapshot->atom_names) {
            const auto id = atom(name.second).id;
            if (id > std::numeric_limits<std::uint16_t>::max())
                { error = "isolate atom operand limit exceeded"; return false; }
            atoms.emplace(name.first, static_cast<std::uint16_t>(id));
        }
        for (auto& proto : clone.protos) for (auto& in : proto->code) {
            if (auto source = atom_operand(in)) {
                const auto found = atoms.find(*source);
                if (found == atoms.end()) { error = "invalid source atom operand"; return false; }
                auto* operand = (in.op == OpCode::GetMember || in.op == OpCode::FieldGet ||
                             in.op == OpCode::FieldGetPublic) ? &in.c : &in.b;
                *operand = found->second;
            }
        }
    }
    return true;
}
}
