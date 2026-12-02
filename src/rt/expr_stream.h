#pragma once
// Stream insertion/extraction expression parsing (definitions in
// expr_stream.cpp; declarations live with ExprParser).
//
// Supported expression positions: assignment/declaration RHS, chains, and
// nested forms that do not cross a function boundary. A stream expression
// used as a call argument (take(o << 1)) or operand of a comparison crosses
// the CP17 handle-flow barrier and is refused before execution; propagating
// stream results through calls is the next R10 handle-propagation component.
#include "rt/expr_parser.h"
