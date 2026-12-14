#pragma once
// Placeholder-based caller-scope injection for read_val. String values and
// object keys are unique constants replaced after compilation, so their bytes
// are never re-parsed or interpolated.
#include "rt/value.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nift::rt { struct Program; }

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

struct OmittedBinding {
    std::string name;
    std::string why;
};

// Builds the child-scope source: literal declarations for representable
// bindings, then `return (token)`. Reserved/invocation names and names in the
// compiler's protection list are omitted and returned for a pre-evaluation
// refusal.
bool build_environment_source(const Value& environment, std::string_view token, EnvironmentText& env,
                              std::size_t budget, std::string& source, std::vector<OmittedBinding>& omitted,
                              std::string& error);

// The names a nested evaluation must continue to protect: the current
// protection list plus reserved and non-serializable caller bindings.
void collect_environment_protected_names(const Value& environment, std::vector<std::string>& out);

void substitute_constants(Program& program, const EnvironmentText& env);

} // namespace nift::rt::natives
