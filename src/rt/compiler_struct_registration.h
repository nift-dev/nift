#pragma once
// R8: construction-recipe task shared by the compiler and its cold registration file.
#include <cstdint>
namespace nift::rt::detail {
struct StructFactoryTask { int s = -1; std::uint16_t proto_slot = 0; };
} // namespace nift::rt::detail
