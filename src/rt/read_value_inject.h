#pragma once
// R4: non-JSON inject evaluation against the caller's live lexical environment.
#include "rt/natives/host_ops.h"

namespace nift::rt::natives {

bool live_inject_environment(const Value& environment);
Status eval_live_inject(const Context&, std::string_view source, const Value& environment, Value& out,
                        std::string& error);

} // namespace nift::rt::natives
