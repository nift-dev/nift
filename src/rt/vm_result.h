#pragma once
// Runtime 2.0 VM run result: stop reason, diagnostics and evidence counters.
#include "Diagnostic.h"
#include "rt/proto.h"
#include "rt/source_map.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace nift::rt {
struct VmResult {
    bool host_fault = false;  // independent session job cleanup/terminal failure
    std::string host_fault_message;
    // Cold uncaught-report context; never applied to a caught Error.
    std::vector<nift::detail::DiagnosticFrame> diagnostic_frames;
    StopReason reason = StopReason::None;  // None: the program completed
    std::string message;                   // legacy's message (Error) or the failure (Internal)
    std::uint32_t offset = 0;              // source offset of the failing expression
    // Offset of main's active instruction at the stop (its call inside a callee).
    std::uint32_t main_offset = 0;
    bool returned = false;                 // the script ended with `return value`
    std::string return_text;               // rendering of that value
    bool beyond_legacy_depth = false;      // the call depth exceeded legacy's 64 frames
    // Evidence for the D-018 difference policies (never a change of
    // behaviour): arithmetic that met a number legacy calls large (or went
    // out of range), how much of it ran in code legacy runs on its prepared
    // (loop) evaluator, and whether the error did.
    std::uint64_t large_numbers = 0;
    std::uint64_t large_in_loop_path = 0;
    bool error_in_loop_path = false;
    // Per-line evidence (review CP12 round 1, D4): for each such operation in
    // loop-evaluator code, the index of the output line printed next (the
    // number of lines printed before it), deduplicated; `derived_lines` only
    // those with a large operand. Capped at kMaxEvidenceLines entries each
    // (evidence_truncated: later lines are unattributed).
    std::vector<std::uint64_t> large_lines;
    std::vector<std::uint64_t> derived_lines;
    bool evidence_truncated = false;
    std::uint64_t output_lines = 0;  // newlines printed by the program
    std::size_t heap_peak = 0;       // peak live rt heap seen by budget checks (test evidence)
    std::size_t heap_live = 0;       // live rt heap when the run stopped
    std::string code;        // the stop's diagnostic code when it has a specific one (Fault::code)
    bool catchable = false;  // legacy raises it as a catchable Error
    // CP13B Q5: origin of an uncaught Error, copied out for lifetime safety.
    bool error_origin = false;
    std::string origin_source;
    std::uint32_t origin_line = 0, origin_column = 0;
    bool return_inspection = false;
    SourceOrigin report_origin;  // cold session diagnostics; separate from the Error payload
    std::string statement_text;  // buffered REPL presentation, discarded on failure
    // CP22 coroutine statistics (`coro` false for programs without async code).
    bool coro = false;
    std::uint64_t coro_spawned = 0, coro_switches = 0, coro_preemptions = 0, coro_wakeups = 0;
    std::size_t coro_live_peak = 0;
};
} // namespace nift::rt
