#include "rt/compiler_open_method.h"

#include "rt/builtin_bind.h"
#include "rt/compiler_native_args.h"
#include "rt/op_admission.h"

// Owner decision (2026-12-13): a receiver whose inferred kinds are wider than
// one plain family gets the ordinary method through the R7 dynamic dispatch.
// The reached value validates the operation; arguments are admitted only when
// their evaluation has no observable effect before the receiver check.

namespace nift::rt::detail {

int UnitCompiler::open_method_call(const Node& node, const Node& callee,
                                   std::string_view name, std::uint16_t dst) {
    const KindSet k = kinds(callee.a);
    if ((k & kKindUnknown) != 0 && (k & ~kKindUnknown) == 0) return -1;
// Owner decision (2026-12-13): a receiver whose inferred
// kinds mix plain families (or shared handles) still gets the
// ordinary method through the R7 dynamic dispatch. The reached
// value validates the operation; arguments are admitted only
// when evaluating them has no observable effect before the
// receiver check.
bool struct_may_handle = false;
if (k & kKindStruct)
    for (const StructInfo& info : plan_.structs)
        if (info.method(name)) { struct_may_handle = true; break; }
bool arguments_unobservable = true;
for (std::uint32_t a = 0; a < node.count; ++a)
    if (!unobservable_argument(ast_.list(node)[a])) { arguments_unobservable = false; break; }
unsigned plain_families = 0;
for (const natives::Receiver family : {natives::Receiver::String, natives::Receiver::Number,
         natives::Receiver::Array, natives::Receiver::Object, natives::Receiver::Bool,
         natives::Receiver::Null})
    if ((k & family_kinds(family)) != 0) ++plain_families;
const bool shared_present = (k & kKindShared) != 0;
bool open_admission_ok = plain_families >= 3 || (plain_families == 0 && shared_present);
if (arguments_unobservable && !struct_may_handle && open_admission_ok)
    for (const natives::Receiver family : {natives::Receiver::String, natives::Receiver::Number,
             natives::Receiver::Array, natives::Receiver::Object, natives::Receiver::Bool,
             natives::Receiver::Null}) {
        const KindSet mask = family_kinds(family);
        if (mask == 0 || (k & mask) == 0) continue;
        if (natives::find_builtin(family, name) == nullptr &&
            dispatch_failure(family, name) == DispatchFailure::Refuse) {
            open_admission_ok = false;
            break;
        }
    }
if (arguments_unobservable && !struct_may_handle && open_admission_ok) {
    const auto try_family = [&](natives::Receiver family, KindSet mask) -> int {
        if (mask == 0 || (k & mask) == 0) return -1;
        const natives::BuiltinSpec* method = natives::find_builtin(family, name);
        if (method == nullptr || method->min_args > node.count) return -1;
        if (method->max_args != natives::kVariadic && method->max_args < node.count) return -1;
        return builtin_call(node, *method, callee.a, dst, true) ? 1 : 0;
    };
    for (const natives::Receiver family : {natives::Receiver::String, natives::Receiver::Number,
             natives::Receiver::Array, natives::Receiver::Object, natives::Receiver::Bool,
             natives::Receiver::Null, natives::Receiver::Map, natives::Receiver::Set,
             natives::Receiver::Stack, natives::Receiver::Any}) {
        const int r = try_family(family, family == natives::Receiver::Any
            ? static_cast<KindSet>(kKindAll) : family_kinds(family));
        if (r >= 0) return r == 1;
    }
    for (const natives::Receiver family : {natives::Receiver::Mutex,
             natives::Receiver::Atomic, natives::Receiver::Channel}) {
        const int r = try_family(family, kKindShared);
        if (r >= 0) return r == 1;
    }
}
    return -1;
}

} // namespace nift::rt::detail
