#pragma once
// Prepared-lambda typing fact (CP11), retained by R3.
//
// Legacy's declaration type probe can see the body operand of a lambda
// literal of the exact shape `(param) => "prefix" + param` where the name is
// used nowhere else. A declaration initialised by such a lambda keeps its
// usual unbound-formal typing in the VM; this helper identifies those
// literals for the compiler. The obsolete prepared-declaration outer-binding
// proofs (int-typed parameter copies, imported module integer copies,
// fractional-double argument proofs) were removed with R3.
#include "rt/ast.h"

#include <unordered_set>

namespace nift::rt {

std::unordered_set<NodeId> prepared_lambda_literals(const Ast& ast);

} // namespace nift::rt
