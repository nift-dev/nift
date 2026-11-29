#pragma once
// RuntimeValue-free parameter escaping shared by the legacy parser helpers and
// the VM Host JSON/file natives.
#include <string>

namespace nift::detail {
std::string unescape_parameter_string(const std::string& text);
}
