#pragma once
// R1: validation of sequential native arguments and the compiler-internal
// argument-check builtin that wraps it.
#include "rt/natives/builtin.h"

namespace nift::rt::natives {
Status check_native_argument(const Context& context, const Value& receiver, BuiltinId id, std::uint32_t index,
                             const Value& value, std::string& error);
Status native_arg_check(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status native_family_check(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
} // namespace nift::rt::natives
