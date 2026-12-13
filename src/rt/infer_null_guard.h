#pragma once
// Null-guard and sole-non-null-return flow refinements for inference.

#include "rt/ast.h"

namespace nift::rt::infer_detail {

// `if (x == null) { break/continue/return/throw }`: the rest of the enclosing
// block reads x as non-null. kNoNode when the shape does not match.
NodeId nonnull_return(const Ast& ast, const Node& branch);
NodeId null_guard(const Ast& ast, NodeId id);

} // namespace nift::rt::infer_detail
