#pragma once
// `native::` (D-042, D-044 #2, D-075 #2, D-095; R6): explicit access to the
// public registered native functions, including ones shadowed by user code.
// `native::<name>(...)`, written with nothing around `::` and the `(` straight
// after the name, calls Nift's own native; the VM lexes `native::<name>` as one
// identifier, so the qualifier is resolved at compile time to the existing
// native id. The seven L6 filesystem names keep mandatory qualification in
// VM-default execution; legacy keeps their historical unqualified forms.
// Compiler-internal operator entries (empty names and `<process-...>`) are not
// public: they can never be named after the qualifier.
// `native` is reserved only as this qualifier: no namespace objects or general
// namespaces. Header-only: the CP13 prevalidator (src/rt/parser-sources.txt)
// uses it too.
#include <cstdint>
#include <string>
#include <string_view>

namespace nift::rt {

inline bool native_function_name(std::string_view name) {
    return name == "cat" || name == "cp" || name == "mv" ||  // rt-lint: allow-string-compare compile time
           name == "rm" || name == "ls" || name == "mkdir" ||  // rt-lint: allow-string-compare compile time
           name == "touch";  // rt-lint: allow-string-compare compile time
}

constexpr std::string_view kNativeQualifier = "native::";

// "cp" for "native::cp"; empty for an unqualified name.
inline std::string_view native_qualified(std::string_view name) {
    return name.substr(0, kNativeQualifier.size()) == kNativeQualifier ? name.substr(kNativeQualifier.size())
                                                                        : std::string_view();
}

// True for a public registered native a script may name: a free function in
// the built-in table (receiver None) with a source name, plus `print` (the
// VM's original native). Internal operators have empty names or names in
// angle brackets and are never public.
inline bool native_public_name(std::string_view name) {
    if (name.empty() || name.front() == '<') return false;  // rt-lint: allow-string-compare cold path
    if (name == "print") return true;  // rt-lint: allow-string-compare cold path
    bool found = false;
    constexpr std::string_view none_receiver = "None";
#define NIFT_RT_BUILTIN(id, n, receiver, min, max, result, rule, may_fail, guard) \
    if (std::string_view(n) == name && std::string_view(#receiver) == none_receiver) found = true;
#include "rt/natives/builtin_list.inc"
#undef NIFT_RT_BUILTIN
    return found;
}

// The diagnostics both engines give for a qualifier they cannot use (same text, at the `native` position).
inline const char* native_not_a_function_suffix() {
    return " is not a native function";
}
constexpr const char* kNativeMalformed = "malformed native:: call: write native::name(...)";

// The CP13 prevalidator's rule, in both engines before anything runs (empty: no problem). A qualified identifier
// node is allowed only as a call's callee and only for a public native.
inline std::string native_node_problem(std::string_view text, bool callee) {
    const std::string_view qualified = native_qualified(text);
    if (qualified.empty()) return {};
    if (!callee) return kNativeMalformed;
    return native_public_name(qualified) ? std::string() : std::string(text) + native_not_a_function_suffix();
}

// Inside a region the VM parser could not structure: `native` then `:` (any spacing), or a qualified head outside
// the public natives. Legacy ignores a trailing comment, so a token inside one is not checked.
inline std::string native_token_problem(std::string_view src, std::uint32_t begin, std::uint32_t at,
                                        std::uint32_t end, bool colon_next) {
    const std::string_view text = src.substr(at, end - at);
    if (text.substr(0, 6) != "native") return {};  // rt-lint: allow-string-compare cold path
    char quote = 0;
    for (std::uint32_t k = begin; k < at; ++k) {
        const char c = src[k];
        if (quote) {
            if (c == '\\') ++k;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '/' && k + 1 < at && (src[k + 1] == '/' || src[k + 1] == '*')) {
            return {};
        }
    }
    if (!native_qualified(text).empty()) return native_node_problem(text, true);
    return text == "native" && colon_next ? kNativeMalformed : std::string();  // rt-lint: allow-string-compare cold
}

} // namespace nift::rt
