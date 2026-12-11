#include "rt/infer_struct_method.h"
#include "rt/compiler.h"
#include "rt/structs.h"

// rt-lint: cold-file R8 schema-version-aware method result analysis
namespace nift::rt::infer_detail {

TyRef Inference::struct_method_type(NodeId receiver, const Node& call, int s) {
    const Node& callee = ast_.at(call.a);
    const std::string_view method_name = ast_.text(ast_.at(callee.b));
    const StructInfo& schema = plan_.structs[static_cast<std::size_t>(s)];
    if (!presentation_name(method_name)) {
        // A schema redefined in this unit or an earlier session input may
        // dispatch any version. The result type is the union of every
        // candidate method's result, never the first declaration's only.
        std::size_t declarations = 0;
        for (const StructInfo& info : plan_.structs)
            if (info.name == schema.name) ++declarations;
        const bool ambiguous = declarations > 1 ||
            (session_ && session_->struct_names.count(std::string(schema.name)) != 0);
        if (ambiguous) {
            TyRef result = empty_ty();
            bool any = false;
            for (const StructInfo& info : plan_.structs) {
                if (info.name != schema.name) continue;
                if (const StructMethodInfo* candidate = info.method(method_name)) {
                    result = unite(result, method_call(candidate->function, call));
                    any = true;
                }
            }
            if (any) return result;
            const NodeId* args = ast_.list(call);
            for (std::uint32_t k = 0; k < call.count; ++k) expr(args[k]);
            return empty_ty();
        }
    }
    const StructMethodInfo* method = schema.method(method_name);
    if (presentation_builtin_binds(schema, method_name, call.count, own_this(receiver)))
        return kinds_ty(kKindString);
    if (method != nullptr) return method_call(method->function, call);
    return empty_ty();  // B4: "struct has no method", a run-time error before the arguments
}

} // namespace nift::rt::infer_detail
