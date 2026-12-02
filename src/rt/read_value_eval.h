#pragma once
// read_val's token evaluation on the Runtime 2.0 VM, shared by file and stream
// read_val. The caller has already bounded the token bytes.
#include "rt/natives/host_ops.h"

namespace nift::rt::natives {

Status eval_read_token(const Context&, std::string_view token, const Value* environment, Value& out,
                       std::string& error);

} // namespace nift::rt::natives
