#pragma once
// Placeholder-based caller-scope injection for read_val. String values and
// object keys are unique constants replaced after compilation, so their bytes
// are never re-parsed or interpolated.
#include "rt/value.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace nift::rt { class Program; }

namespace nift::rt::natives {

struct EnvironmentText {
    std::unordered_map<std::string, Value> strings;  // placeholder -> string value
    std::unordered_map<std::string, std::string> keys;  // placeholder -> object key
    std::string prefix;
    std::string token_text;  // collision check against the whole token
    std::size_t limit = static_cast<std::size_t>(-1);  // per-binding source budget
    std::uint64_t next = 0;

    std::string placeholder();
};

bool append_environment_literal(const Value& value, int depth, std::string& out, EnvironmentText& env,
                                std::string& error);
void substitute_constants(Program& program, const EnvironmentText& env);

} // namespace nift::rt::natives
