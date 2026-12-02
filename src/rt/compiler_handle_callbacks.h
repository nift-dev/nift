#pragma once
// Handle-producing callback results stored by aggregate array methods.
#include "rt/compiler_handles.h"

namespace nift::rt::detail {

// True when `id` lies in a callback whose result would be stored by an
// aggregate-producing array method (map, sort_by, group_by, ...). Callbacks
// that only consume a handle and return a scalar stay supported.
bool handle_in_aggregate_callback(const Ast& ast, NodeId id, const std::vector<NodeId>& parent,
                                  const UnitKinds& kinds, const UnitPlan& plan);

} // namespace nift::rt::detail
