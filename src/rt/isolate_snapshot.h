#pragma once
// Immutable shared program-snapshot graph and per-Coro cache contract.
#include "rt/isolate_task.h"
#include "rt/isolate_transfer.h"
#include "rt/proto.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>
namespace nift::rt {
// Immutable program snapshot shared by compatible parallel tasks spawned from
// the same source Program/first range. Workers read it read-only and clone
// their own mutable execution image; per-task input graphs remain task-local.
struct ParallelProgramSnapshot {
    const Program* source = nullptr;
    const TransferProtoMap* map = nullptr;
    std::uint64_t map_domain = 0;
    std::size_t first = 0;
    std::shared_ptr<const Program> program;
    TransferGraph constants_graph;
    std::vector<std::size_t> constant_counts;
    std::vector<std::uint32_t> proto_wires;
    std::vector<std::pair<std::uint16_t, std::string>> atom_names;
};
bool snapshot_isolate_program_cached(const Program& source, const TransferProtoMap& map,
                                     IsolateTaskInput& input, std::shared_ptr<const Program>& metadata,
                                     std::string& error, std::size_t first,
                                     std::shared_ptr<ParallelProgramSnapshot>& cache);
bool remap_isolate_atoms(Program& clone, const IsolateTaskInput& input, std::string& error);
}
