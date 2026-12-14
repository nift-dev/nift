#pragma once
// R8: the runtime recipe of one registered schema version. The current recipe
// is keyed by name (constructor precedence); every version is also kept so an
// instance can dispatch the methods of the descriptor it was constructed from.
#include "rt/struct_type.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nift::rt {

struct Program;
struct Proto;

struct StructMethodRecipe {
    std::string name;
    const Proto* proto = nullptr;
    bool priv = false;
};

struct StructRecipe {
    std::shared_ptr<const StructType> type;
    std::shared_ptr<const Program> owner;
    const Proto* factory = nullptr;
    std::uint16_t arity = 0;
    std::vector<StructMethodRecipe> methods;
};

} // namespace nift::rt
