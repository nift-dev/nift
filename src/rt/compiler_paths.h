#pragma once
// Call-argument element paths and member-chain attribution (legacy location rules).
#include "rt/compiler_expr.h"

#include <cstdint>
#include <string_view>

namespace nift::rt::detail {

// R7 diagnostics: the receiver-group start of an outer postfix link, and
// whether the native print argument reaches a node through postfix links only.
bool grouped_receiver_group_start(std::string_view src, const Node& member, std::uint32_t& start, bool& call_link);
std::uint32_t member_enclosing_group_start(std::string_view src, const Node& member);
bool print_arg_postfix_path(const Ast& ast, const Node* print_arg, const Node& target);

} // namespace nift::rt::detail
