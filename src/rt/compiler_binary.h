#pragma once
// Binary operator lowering (arithmetic, ordering, concatenation and guards).
#include "rt/compiler_expr.h"

namespace nift::rt::detail {

OpCode fused_not_jump(Op op);
bool ordering_kinds_ok(KindSet l, KindSet r);

// A broad unproved operand union whose actual families the run-time opcode
// validates (not kKindUnknown; includes at least one numeric/string family).
bool dynamic_operand_union(KindSet l, KindSet r);

} // namespace nift::rt::detail
