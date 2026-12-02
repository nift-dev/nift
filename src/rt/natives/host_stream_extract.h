#pragma once
// Internal native for the compiler's typed stream-extraction statement.
#include "rt/natives/host_ops.h"

namespace nift::rt::natives {

Status stream_read_val(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status stream_write_val(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);

// Compiler-internal stream operator entry points (no source method name).
Status stream_extract_value(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status stream_insert(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);

} // namespace nift::rt::natives
