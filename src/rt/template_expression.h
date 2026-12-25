#pragma once
// CP24/v4.22 template expression interface; compilation only.
#include "rt/template_internal.h"

#include <set>

namespace nift::rt::template_detail {
bool expression_allowed(std::string_view expression, const std::set<std::string>& variables = {},
                        bool* host_effects = nullptr);
}
