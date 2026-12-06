#pragma once
// R4: caller live environment collection and wrapper-source construction for
// non-JSON inject evaluation.
#include "rt/natives/host_ops.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nift::rt::natives {

struct RawLiveBinding {
    std::string name;
    bool global = false;
    Value value;
    Value initial;
    bool live = true;
    std::uint16_t slot = 0;
    std::uint16_t type_slot = 0;
    std::uint32_t kinds = 0;
    bool readonly = false, const_array = false, const_scalar = false, commit = false;
};

struct LiveEnvironment {
    std::vector<RawLiveBinding> bindings;
    std::vector<std::string> protected_names;
    std::vector<Value> globals;
    std::vector<std::uint8_t> ready;
    std::string wrapper;
};

Status collect_live_environment(const Context&, std::string_view token, const Value& environment,
                                LiveEnvironment& out, std::string& error);
bool live_value_serializable(const Value&);
bool live_value_contains_function(const Value&, int depth = 0);

} // namespace nift::rt::natives
