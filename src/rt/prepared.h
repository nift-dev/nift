#pragma once
// Contexts that used to be "prepared" (R3).
//
// Legacy runs loop bodies, and functions called from them, through a second
// evaluator (src/ParserTemplate.cpp prepare_loop_body / execute_prepared,
// src/Ast.cpp parse_expression). Earlier checkpoints modelled the parts whose
// meaning differed by refusing them. R3 gives declarations their ordinary
// lexical meaning in every context instead: a declaration is resolved and
// typed from its own scope and initializer, never from the caller's scope or
// from the state at preparation time. The refusals prepared-decl-type,
// prepared-fn-unprepared and string-arg-type are therefore gone.
//
// Two legacy-preparation facts remain useful to the compiler as context
// information (they do not refuse anything):
//   loop_called      functions reachable from a loop condition or body
//                    (transitively). Legacy evaluates their calls with its
//                    prepared call convention; the VM keeps using this only
//                    for wording/evidence and for genuinely unsupported
//                    context-sensitive constructs.
//   lambda_literals  the lambda literals for which the legacy type probe can
//                    see a body operand (CP11); used by declaration typing
//                    for unbound formals.
#include "rt/infer.h"
#include "rt/resolver.h"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace nift::rt {

struct PreparedRefusal {
    bool refused = false;  // always false since R3; kept for the compiler interface
    std::string reason;
    std::uint32_t offset = 0;
    // Functions legacy may call from prepared (loop) code, transitively
    // (over-approximated).
    std::vector<bool> loop_called;
    std::unordered_set<NodeId> lambda_literals;
};

// `kinds`: retained for the interface (R3 no longer needs outer-binding proofs).
PreparedRefusal check_prepared_contexts(const Ast& ast, NodeId root, const UnitPlan& plan, const UnitKinds* kinds,
                                       bool standalone);

} // namespace nift::rt
