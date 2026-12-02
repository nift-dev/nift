#include "rt/refusal_text.h"

#include <cstddef>
#include <string_view>
#include <vector>

// rt-lint: cold-file user-facing diagnostic text, once per refused unit

namespace nift::rt {

namespace {

// Refusal families by reason prefix (the families of the CP25-R
// classification, tests/runtime2/cp25/classification.tsv). `%` is replaced by
// the text after the first ':' of the reason. First match wins; an exact
// reason is listed before its family prefix.
struct Family { std::string_view prefix; std::string_view text; };
constexpr Family kFamilies[] = {
    {"parse-error", "syntax the VM parser does not accept"},
    {"opaque:template-text", "template text inside a script"},
    {"opaque:", "source the VM parser does not structure (%)"},
    {"callable:", "the call `%()`"},
    {"method:", "the method call `.%()`"},
    {"builtin-bytes:", "bytes values with `%()`"},
    {"builtin-receiver:", "`%()` on this kind of receiver"},
    {"builtin-arity:", "`%()` with this number of arguments"},
    {"type:mul", "an operation whose operand types the VM cannot prove (*)"},  // slot 1: was type:*
    {"type:", "an operation whose operand types the VM cannot prove (%)"},
    {"static-error:", "a statically certain program error the VM does not reproduce yet (%)"},
    {"statement:Command", "a shell command line inside a script"},
    {"extraction-destination", "an extraction destination other than a string, number or boolean"},
    {"statement:TemplateStmt", "a template statement inside a script"},
    {"statement:Import", "an import statement in this position"},
    {"statement:Export", "an export statement in this position"},
    {"statement:", "the `%` statement"},
    {"import-link", "this combination of imported modules"},
    {"import-scope:invocation-binding", "an imported module that names the entry script's `args` or `cmd`"},
    {"import-scope:invocation-ambiguous", "a use of `args` or `cmd` in an imported module whose binding is not proved"},
    {"import-", "this form of import"},
    {"module-host-op:", "the host operation `%()` in a program with imports"},
    {"module-bare-return", "a bare `return` at an imported module's top level"},
    {"export-struct", "exporting a struct from a module"},
    {"coro-module-init-task", "starting a task while an imported module initialises"},
    {"coro-module-capture", "a task that captures an imported module's state"},
    {"coro-module-private-async",
     "calling an async function from an imported module's code, or a module's async function through a value"},
    {"coro-module-before-import", "a task that reaches a module imported after it starts"},
    {"coro-", "this coroutine or async usage"},
    {"interpolation:", "this string interpolation (%)"},
    // D-063 collections (bounded subset)
    {"for-collection", "a for loop over a map, set or stack"},
    {"collection-receiver:", "`.%()` on a value that may be different kinds of collection or other values"},
    {"collection-callback:", "the callback method `.%()` on a map, set or stack"},
    {"collection-const", "mutating a const map, set or stack"},
    {"collection-loop-binding", "mutating a map, set or stack through a loop binding"},
    {"collection-argument:", "a map, set or stack (or a value that may hold one) as an argument of `%()`"},
    {"collection-element:", "`.%()` on an array or object that may hold a map, set or stack"},
    {"collection-callback-key:", "a callback of `.%()` that may return a map, set or stack"},
    {"collection-identity-key", "a struct or handle as a map key or set member"},
    {"collection-object-key", "an object as a map key or set member"},
    {"collection-mutable-key", "a map, set or stack (a mutable reference) as a map key or set member"},
    {"reference-guard:", "an array or object use whose output would change once arrays and objects are references (%)"},
    {"eval:collection-result", "a map, set or stack as the result of `nift eval`"},
    {"same:argument-shape", "`same()` with an argument that is not a plain name"},
    {"context:", "a context-dependent legacy behaviour (%)"},
    {"struct-this-binding", "a loop or catch binding named `this` inside a struct"},
    {"struct-", "this struct feature"},
    {"session:", "this statement in an interactive session (%)"},
    {"aliasing", "shared references to arrays or objects (aliasing)"},
    {"alias-argument", "passing an aliased array or object as an argument"},
    {"path-in-call-argument", "an element path as a call argument"},
    {"declare-const", "this use of a const binding"},
    {"declare-pattern", "this declaration pattern"},
    {"assign-free-name", "assignment to a name that is not declared"},
    {"free-name", "a name that is not declared in this scope"},
    {"unresolved-name", "a name the VM cannot resolve"},
    {"fn-name-reserved", "a function named like a built-in"},
    {"minify-path-mode", "minify without two arguments and a proven string format"},
    {"native-unqualified", "calling cat, cp, mv, rm, ls, mkdir or touch without `native::`"},
    {"param-name-reserved", "a parameter named like a built-in"},
    {"binding-name-reserved", "a binding named like a built-in"},
    {"binding-call-reserved", "calling a binding named like a built-in"},
    {"fn-called-before-declaration", "calling a function before its declaration"},
    {"fn-", "this function declaration form"},
    {"lambda-variadic", "a variadic lambda"},
    {"spread", "the spread operator"},
    {"prepared-", "a legacy prepared-declaration behaviour"},
    {"string-arg-type", "a string literal argument typed by its text"},
    {"index-target", "this index assignment target"},
    {"index-assign-target", "this index assignment target"},
    {"compound-target", "this compound assignment target"},
    {"postfix-spelling", "this postfix operator spelling"},
    {"jump-", "this break or continue placement"},
    {"error-result-expression", "a statement whose result is an Error value"},
    {"expression-statement", "this expression statement"},
    {"shebang-nested-comment", "a shebang comment inside a function or block"},
    {"shebang-statement", "a shebang line after the first line"},
    {"non-transferable", "a value that cannot cross into the VM"},
    {"host-handle-flow", "this flow of host handles"},
    {"assign-catch-binding", "assignment to a catch binding"},
    {"assign-target", "this assignment target"},
    {"await-", "this use of await"},
    {"binary-operator", "this binary operator"},
    {"logical-operator", "this logical operator"},
    {"unary-operator", "this unary operator"},
    {"compound-operator", "this compound assignment operator"},
    {"comparison-chain", "a chained comparison"},
    {"prefix-not-precedence", "this prefix operator precedence"},
    {"binding-shadows-fn", "a binding that shadows a function"},
    {"builtin-arg-fault-context", "a built-in argument error in this context"},
    {"builtin-lazy-args:", "lazily evaluated arguments of `%()`"},
    {"builtin-plain-arg:", "this argument to `%()`"},
    {"builtin-presentation-chain", "this chain of built-in calls"},
    {"presentation-struct-method:", "`.%()` on a value that may be an instance of a struct declaring its own "
                                    "`%()` method (choosing the method or the built-in at run time)"},
    {"export-", "this form of export"},
    {"expression-nesting", "expression nesting deeper than the VM compiler's limit"},
    {"for-", "this for-loop form"},
    {"host-literal-arg", "a literal argument to a host operation"},
    {"incdec-target", "this increment or decrement target"},
    {"lambda-", "this lambda form"},
    {"legacy-method-precedence", "calling an object field whose name legacy reserves as a method"},
    {"number-literal", "this number literal"},
    {"string-literal", "this string literal"},
    {"object-duplicate-key", "an object literal with a duplicate key"},
    {"object-key", "this object key"},
    {"param-duplicate", "duplicate parameter names"},
    {"param-shadows-fn", "a parameter that shadows a function"},
    {"param-type-unpredicted", "a parameter whose type the VM cannot predict"},
    {"path-in-index", "an element path inside an index"},
    {"postfix-receiver", "a member access or call on this kind of expression"},
    {"push-receiver", "push() on this receiver"},
    {"text-type-name", "this type name"},
    {"throw-expression", "this throw expression"},
    {"too-many-functions", "more functions than the VM supports"},
    {"trailing-comma", "a trailing comma"},
    {"round-limit", "a program beyond the VM compiler's analysis limits"},
    {"path", "this path expression"},
    {"limit:", "a program beyond the VM compiler's limits (%)"},
    {"analysis-limit:", "a program beyond the VM compiler's analysis limits (%)"},
    {"nesting-limit", "nesting deeper than the VM compiler's limit"},
};

bool plain_shell_word(const std::string& word) {
    if (word.empty()) return false;
    for (const char c : word) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.' || c == '/' || c == '=' || c == ':' || c == ',' ||
                        c == '+' || c == '@' || c == '%';
        if (!ok) return false;
    }
    return true;
}

std::string shell_quote(const std::string& word) {
    if (plain_shell_word(word)) return word;
    std::string out = "'";
    for (const char c : word) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

std::vector<std::string>& invocation() {
    static std::vector<std::string> arguments;
    return arguments;
}

bool& invocation_recorded() {
    static bool recorded = false;
    return recorded;
}

} // namespace

std::string describe_refusal(const std::string& reason) {
    for (const Family& family : kFamilies) {
        if (reason.compare(0, family.prefix.size(), family.prefix) != 0) continue;
        const std::size_t colon = reason.find(':');
        const std::string detail = colon == std::string::npos ? reason : reason.substr(colon + 1);
        std::string out;
        for (const char c : family.text) {
            if (c == '%') out += detail;
            else out += c;
        }
        return out;
    }
    return "a language feature";
}

void set_invocation_arguments(int argc, char** argv) {
    auto& arguments = invocation();
    arguments.clear();
    for (int k = 1; k < argc; ++k) arguments.emplace_back(argv[k] ? argv[k] : "");
    invocation_recorded() = true;
}

std::string legacy_command_hint(const std::string& fallback) {
    std::string out = "NIFT_VM=0 nift";
    if (!invocation_recorded()) return out + ' ' + fallback;
    for (const std::string& argument : invocation()) out += ' ' + shell_quote(argument);
    return out;
}

namespace {
// `executed` is the not-executed note: a whole program for a file, -e/-c,
// stdin or eval unit; one statement for a session, whose earlier statements
// may have run (what happens next - stop or continue at a tty prompt - is the
// session's own note).
std::string refusal_notes(const char* executed, const std::string& fallback) {
    return std::string(executed) +
           "note: to run it on the legacy interpreter: " + legacy_command_hint(fallback) + "\n"
           "note: please report unsupported programs at https://github.com/nift-dev/nift/issues\n";
}

// D-062: a write to `args`/`cmd` is a program error rejected before execution,
// not a missing VM feature: no "not supported yet", no legacy instruction
// (legacy fails on it too) and no request to report it.
constexpr std::string_view kInvocationAssign = "invocation-assign:";
bool invocation_assign(const std::string& reason) { return reason.rfind(kInvocationAssign, 0) == 0; }
std::string invocation_assign_text(const std::string& reason) {
    return "cannot assign to `" + reason.substr(kInvocationAssign.size()) +
           "`: the script invocation bindings `args` and `cmd` are read-only\n";
}
// L6 (D-075 #2, the approved VM-only breaking change): how to migrate.
std::string native_hint(const std::string& reason) {
    return reason == "native-unqualified"  // rt-lint: allow-string-compare cold path
               ? "note: Runtime 2.0 calls them as native::name(...), for example native::cp(\"a\", \"b\"); a user "
                 "function of that name is an ordinary function\n"
               : std::string();
}
std::string invocation_assign_hint(const std::string& reason) {
    const std::string name = reason.substr(kInvocationAssign.size());
    return "note: declare a new binding instead (`my_" + name + " := " + name + "`), or replace it with a top-level `" +
           name + " := ...` before any use of it\n";
}
} // namespace

std::string vm_refusal_diagnostic(const std::string& where, const std::string& reason, const std::string& fallback) {
    if (invocation_assign(reason))
        return "error: " + where + ": " + reason + ": " + invocation_assign_text(reason) +
               "note: the program was not executed: no part of it ran\n" + invocation_assign_hint(reason);
    return "error: " + where + ": not compiled for the VM (" + reason + "): " + describe_refusal(reason) +
           " is not supported by the Runtime 2.0 VM yet\n" + native_hint(reason) +
           refusal_notes("note: the program was not executed: no part of it ran\n", fallback);
}

std::string vm_session_refusal_diagnostic(const std::string& where, const std::string& reason,
                                          const std::string& fallback, bool stops,
                                          const std::string& interrupted_file, const std::string& interrupted_at) {
    const bool program_error = invocation_assign(reason);
    const std::string head = "error: " + where + ": NIFT_VM session refused: " + reason + ": " +
        (program_error ? invocation_assign_text(reason)
                       : describe_refusal(reason) + " is not supported by the Runtime 2.0 VM yet\n" +
                             native_hint(reason));
    const auto notes = [&](const std::string& executed) {
        return program_error ? executed + invocation_assign_hint(reason) : refusal_notes(executed.c_str(), fallback);
    };
    if (!interrupted_file.empty()) {
        const std::string at = interrupted_at.empty() ? std::string("here") : "at " + interrupted_at;
        return head + notes("note: this statement was not executed; earlier statements in this session may "
                            "already have executed\nnote: initialisation from " + interrupted_file +
                            " was interrupted " + at + "; later statements in it were not run\n"
                            "note: the session continues at the prompt\n");
    }
    return head + notes(stops ? "note: this statement was not executed; earlier statements in this session may "
                                "already have executed\n"
                                "note: the session stopped here: no later input was run (exit status 1)\n"
                              : "note: this statement was not executed; earlier statements in this session may "
                                "already have executed\n"
                                "note: the session continues; the statement left no definitions or effects\n");
}

} // namespace nift::rt
