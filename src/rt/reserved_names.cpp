#include "rt/reserved_names.h"

#include <algorithm>
#include <iterator>
#include <unordered_set>

// rt-lint: cold-file names are checked at compile and validation time only, never on the VM hot path

// Self-contained (no RuntimeValue): the CP13 prevalidator's binding rule uses
// it too (src/rt/parser-sources.txt).

namespace nift::rt {

bool reserved_syntax_name(std::string_view name) {
    // Genuine language syntax/constructs only. Every registered native,
    // including the L6 seven and legacy-only built-ins, is intentionally absent.
    static const std::unordered_set<std::string_view> names = {
        "fn", "struct", "enum", "import", "export", "return", "throw", "try", "catch", "if", "else",
        "while", "for", "break", "continue", "const", "immut", "true", "false", "null", "this",
        "self", "lambda", "async", "await",
    };
    return names.count(name) != 0;
}

bool reserved_metadata_name(std::string_view name) {
    // Template frontmatter/metadata and the @for loop descriptor. The template
    // engine keeps these bindings; ordinary script declarations do not.
    static const std::unordered_set<std::string_view> names = {
        "title", "name", "content-path", "output-path", "template-path",
        "build-timezone", "build-time", "build-UTC-time", "build-date",
        "build-UTC-date", "build-YYYY", "build-YY", "build-OS", "loop",
        "content", "input", "script",
    };
    return names.count(name) != 0;
}

bool reserved_invocation_name(std::string_view name) {
    return name == "args" || name == "cmd";  // rt-lint: allow-string-compare cold path
}

bool reserved_name(std::string_view name) {
    // `loop` is the @for metadata object injected by the language; it is a
    // reserved construct in script code too (other template metadata stays a
    // template-binding concern).
    return reserved_syntax_name(name) || reserved_invocation_name(name) ||
           name == "loop";  // rt-lint: allow-string-compare cold path
}

bool legacy_field_call_refused(std::string_view name) {
    static constexpr std::string_view names[] = {  // sorted (binary search); C145 review-f5 F6 table
        "all", "any", "append", "cat", "count", "count_by", "cwd", "done", "elapsed", "env", "filter", "find",
        "find_index", "group_by", "group_by_each", "index_by", "insert", "insert_after", "insert_before", "map",
        "max_by", "min_by", "partition", "pause", "paused", "pipe", "prepend",
#if defined(NIFT_C145_MUTANT) && NIFT_C145_MUTANT == 5  // mutant 5: one of the 10 over-refused names (push) added
        "push",
#endif
        "read_all_bytes", "read_bytes", "read_val", "reduce", "replace_once", "reset", "resume", "run", "running",
        "sort_by", "start", "status", "stderr", "stdin", "stdout", "stop", "unique_by", "write_bytes", "write_val",
    };
#if defined(NIFT_C145_MUTANT) && NIFT_C145_MUTANT == 4  // mutant 4: the F6 guard removed
    return false;
#endif
    return std::binary_search(std::begin(names), std::end(names), name);
}

} // namespace nift::rt
