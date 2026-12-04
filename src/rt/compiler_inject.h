#pragma once
// R4: compiler lowering for general inject(path).
#include "rt/compiler_expr.h"

#include <string>
#include <vector>

namespace nift::rt::detail {

// Parent protection/omitted names inherited by a nested evaluation. The
// pointer is only live while the child source is compiled.
void set_inject_protected_names(const std::vector<std::string>* names);
const std::vector<std::string>* inject_protected_names();

} // namespace nift::rt::detail
