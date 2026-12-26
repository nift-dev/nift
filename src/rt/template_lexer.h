#pragma once
// CP24 template lexer interface; compilation only.
#include "rt/template_internal.h"

namespace nift::rt::template_detail {
Lowered lower(std::string_view source, bool website,
              const std::vector<std::string>& inherited_variables = {});
}
