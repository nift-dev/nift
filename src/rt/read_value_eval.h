#pragma once
// read_val's token evaluation on the Runtime 2.0 VM, shared by file and stream
// read_val. The caller has already bounded the token bytes.
#include "rt/natives/host_ops.h"

namespace nift::rt::natives {

Status eval_read_token(const Context&, std::string_view token, const Value* environment, Value& out,
                       std::string& error);

// R4: evaluate a non-JSON injection source as one expression on the bounded
// Runtime 2.0 VM. The caller supplies the same literal-encodable binding
// snapshot as read_val. Nested inject() is the only host operation admitted;
// declarations, assignments and mutating methods are refused (a snapshot
// cannot write the caller's bindings), never evaluated with the mutation lost.
Status eval_inject_source(const Context&, std::string_view source, const Value* environment, Value& out,
                          std::string& error);

} // namespace nift::rt::natives
