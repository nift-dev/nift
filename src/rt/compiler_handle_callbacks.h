#pragma once
// Handle-producing callback results stored by aggregate array methods.
#include "rt/compiler_handles.h"

namespace nift::rt::detail {

// True when `id` lies in a callback whose result would be stored by an
// aggregate-producing array method (map, sort_by, group_by, ...). Callbacks
// that only consume a handle and return a scalar stay supported.
bool handle_in_aggregate_callback(const Ast& ast, NodeId id, const std::vector<NodeId>& parent,
                                  const UnitKinds& kinds, const UnitPlan& plan);

// True when a callable value is transferred across a task boundary while it
// depends on a handle from outside that callable (thread/async arguments,
// factories, aggregate members, or task returns). Synchronous callable use is
// not a transfer. A callable that creates and uses its own local handle is
// allowed.
bool handle_task_transfer_refused(const Ast& ast, const UnitPlan& plan, const UnitKinds& kinds,
                                  const std::vector<NodeId>& parent, std::string& reason,
                                  std::uint32_t& offset);

} // namespace nift::rt::detail
